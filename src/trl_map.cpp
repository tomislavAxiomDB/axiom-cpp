#include "trl_map.h"
#include "io_retry.h"
#include "storage_io.h"
#include "storage_fd_guard.h"
#include "bucket_metadata.h"
#include "run_generation.h"
#include "compaction_route_pipeline.h"
#include "published_route_sort.h"
#include "flush_hash_sort.h"
#include "replay_batch.h"
#include "published_route_provenance.h"
#include "packed_route_bits.h"
#include "packed_route_insert.h"
#include "packed_route_stream.h"
#include "phase_trace.h"
#include "debug_flight_recorder.h"
#include "vma_name.h"
#include <pthread.h>
#include <zstd.h>
#include <chrono>
#include <cmath>
#include <algorithm>
#include <unordered_set>
#include <unordered_map>
#include <cstring>
#include <cstdlib>
#include <cstdint>
#include <cctype>
#include <thread>
#include <vector>
#include <iostream>
#include <iomanip>
#include <cassert>
#include <stdexcept>
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <iterator>
#include <cinttypes>
#include <cerrno>
#include <numeric>
#include <optional>
#include <queue>
#include <shared_mutex>
#if defined(__GLIBC__)
#include <malloc.h>
#endif

#include <nlohmann/json.hpp>

// Define XXH_INLINE_ALL to use xxhash as header-only
#define XXH_INLINE_ALL
#include <xxh3.h>

// ─── Userspace RCU (memb flavor): layout snapshot publication ───────────────
//
// _LGPL_SOURCE selects the static-inline read-side fast path (thread-local
// counter bump; no cross-.so call, no atomic RMW, no shared cache line).
#define _LGPL_SOURCE
#include <urcu/urcu-memb.h>
#include <urcu/pointer.h>

namespace {

using axiom::detail::kPublishedRadixFixedScratchBytes;

// One lazy parent may fan out by at most this many quotient bits. The bound is
// large enough for active-incoming capacity preparation (which can jump more
// than the governor's usual few bits) while capping per-parent child metadata
// at 4096 counters/positions.
constexpr uint32_t kMaxLazyWidenBitsPerMigration = 12;
constexpr size_t kMaxLazyWidenFanout =
    size_t{1} << kMaxLazyWidenBitsPerMigration;

static void SortPublishedRecordsInPlace(
    uint64_t* hashes, uint8_t* masks, size_t n, size_t mask_bytes,
    unsigned known_prefix_bits = 0) {
    // The bounded small-leaf finish is the default; =0 retains the old radix.
    // Cached once per process, outside the per-record/leaf work.
    static const bool finish_small_leaves = [] {
        const char* value = std::getenv("AXIOM_PUBLISHED_SORT_SMALL_LEAVES");
        return value == nullptr || std::strcmp(value, "1") == 0;
    }();
    axiom::detail::SortPublishedRecordsInPlace(
        hashes, masks, n, mask_bytes, finish_small_leaves, known_prefix_bits);
}

#if defined(__SANITIZE_THREAD__)
// liburcu is not itself TSAN-instrumented, so expose its grace-period edge to
// the sanitizer without changing production synchronization or read cost.
std::shared_mutex g_tsan_rcu_edge;
#endif

// urcu-memb requires each reader thread to be registered before its first
// read-side critical section. Registration is per-thread, once; the guard
// below does it lazily via a thread_local, so arbitrary threads (flush
// workers, client threads, benchmarks) can call into TRLMap with zero setup.
struct RcuThreadRegistration {
    RcuThreadRegistration() { urcu_memb_register_thread(); }
    ~RcuThreadRegistration() { urcu_memb_unregister_thread(); }
};

// RAII read-side critical section. While alive, any Layout snapshot obtained
// via rcu_dereference cannot be freed by the widen writer (it waits a grace
// period after publishing a successor). Cheap enough for every Get/Put.
struct RcuReadGuard {
    RcuReadGuard() {
        static thread_local RcuThreadRegistration reg;
#if defined(__SANITIZE_THREAD__)
        g_tsan_rcu_edge.lock_shared();
#endif
        urcu_memb_read_lock();
    }
    ~RcuReadGuard() {
        urcu_memb_read_unlock();
#if defined(__SANITIZE_THREAD__)
        g_tsan_rcu_edge.unlock_shared();
#endif
    }
    RcuReadGuard(const RcuReadGuard&) = delete;
    RcuReadGuard& operator=(const RcuReadGuard&) = delete;
};

void TrlSynchronizeRcu() {
    urcu_memb_synchronize_rcu();
#if defined(__SANITIZE_THREAD__)
    // The exclusive acquire observes every completed sanitizer-side reader
    // critical section. It occurs after the real liburcu grace period.
    std::unique_lock<std::shared_mutex> edge(g_tsan_rcu_edge);
#endif
}

// Pipeline hint for a spin-wait iteration: costs tens of cycles, issues no bus
// traffic (unlike a bare load loop, which keeps the cache line hot), and — the
// point here — makes no syscall.
inline void TrlCpuPause() {
#if defined(__x86_64__) || defined(__i386__)
    __builtin_ia32_pause();
#elif defined(__aarch64__)
    __asm__ __volatile__("yield" ::: "memory");
#else
    std::atomic_signal_fence(std::memory_order_seq_cst);
#endif
}

// Per-chunk spinlock over an explicit lock array. One helper for live and
// staging tables alike — the array is always taken from the Layout snapshot
// (or its MigrationState), never from a mutable member, so a held lock always
// matches the table being touched.
//
// Waiting strategy: uncontended CAS, else a PAUSE spin whose budget doubles up
// to a cap, and only then sched_yield.
//
// The previous strategy spun just 4 relaxed loads (a few nanoseconds) before
// calling std::this_thread::yield(). Under the flush fan-out — 20 flush threads
// plus compaction workers all inserting into L0, whose bitspace spans only a
// few hundred chunks, so collisions are the norm rather than the exception —
// that produced a MEASURED 5.09 million sched_yield syscalls/sec, versus 369k
// futex/sec and 4.6k write/sec in the same window. Every one of those syscalls
// takes the kernel runqueue spinlock, which is what showed up in the profile as
// ~10% of all load CPU (_raw_spin_lock 4.6% + __schedule 2.0% +
// pv_queued_spin_unlock 2.0% + pv_queued_spin_lock_slowpath 1.2%). Waiting in
// userspace keeps that CPU for real work.
//
// The yield is retained for the case it legitimately covers: the holder was
// descheduled (more runnable threads than cores), where continuing to spin
// burns a whole timeslice to no purpose. The cap bounds pre-yield spinning to
// roughly the duration of one chunk rebuild, so a genuinely long hold still
// surrenders the CPU.
inline void LockChunkAt(std::atomic<uint8_t>* locks, uint64_t chunkIdx,
                        uint64_t* contended = nullptr,
                        uint64_t* wait_ns = nullptr) {
    std::atomic<uint8_t>& lk = locks[chunkIdx];
    uint8_t expected = 0;
    if (__builtin_expect(
            lk.compare_exchange_strong(expected, 1, std::memory_order_acquire), 1)) {
        return;  // uncontended fast path
    }
    if (contended != nullptr) ++*contended;
    const auto wait_begin = wait_ns != nullptr
        ? std::chrono::steady_clock::now()
        : std::chrono::steady_clock::time_point{};
    constexpr unsigned kSpinStart = 16;
    constexpr unsigned kSpinCap = 512;
    unsigned budget = kSpinStart;
    for (;;) {
        for (unsigned i = 0; i < budget; ++i) {
            if (lk.load(std::memory_order_relaxed) == 0) break;
            TrlCpuPause();
        }
        expected = 0;
        if (lk.compare_exchange_strong(expected, 1, std::memory_order_acquire)) {
            if (wait_ns != nullptr) {
                *wait_ns += static_cast<uint64_t>(
                    std::chrono::duration_cast<std::chrono::nanoseconds>(
                        std::chrono::steady_clock::now() - wait_begin).count());
            }
            return;
        }
        if (budget < kSpinCap) budget <<= 1;
        else std::this_thread::yield();
    }
}

inline void UnlockChunkAt(std::atomic<uint8_t>* locks, uint64_t chunkIdx) {
    locks[chunkIdx].store(0, std::memory_order_release);
}

struct TrlMallocFootprint {
    uint64_t allocation_bytes = 0;
    uint64_t overhead_bytes = 0;
};

// Charge the complete allocator-side footprint of one live malloc allocation,
// not merely the requested payload. On glibc, malloc_usable_size includes bin
// and page rounding; one size_t is the in-band chunk header not exposed as
// usable storage. (The other apparent header word aliases the preceding live
// chunk's usable tail and must not be charged twice.) Other allocators retain
// exact requested-byte accounting rather than inventing an overhead estimate.
TrlMallocFootprint TrlAllocationFootprint(const void* ptr,
                                          uint64_t requested_bytes) {
    if (ptr == nullptr) return {};
    uint64_t allocation_bytes = requested_bytes;
#if defined(__GLIBC__)
    allocation_bytes = std::max<uint64_t>(
        requested_bytes,
        static_cast<uint64_t>(
            malloc_usable_size(const_cast<void*>(ptr)))) + sizeof(size_t);
#endif
    return {allocation_bytes, allocation_bytes - requested_bytes};
}

}  // namespace

// ─── Rinne pool: per-chunk entries buffer access ────────────────────────────
//
// A chunk's packed entries live in a Rinne pool block addressed by a stable
// handle (Chunk::entries_handle). The physical address is obtained by pinning
// and translating the handle; while pinned, Rinne guarantees the block will not
// be relocated, so the translated pointer is stable for the pin's duration.
//
// Discipline (all access happens under the chunk/staging lock, which serializes
// pin/release for a given handle to a single thread):
//   * Pin before dereferencing; release before dropping the chunk lock.
//   * NEVER hold a pin across rinne_hrealloc/rinne_hfree of the same handle:
//     Reallocate mints a NEW handle and inline-frees the old one, so a pin on
//     the old handle would be stranded and the address would move. Release,
//     realloc (reassigning the returned handle), then re-pin.

// Pin+translate a chunk's entries handle; nullptr for an unallocated (0) handle.
static inline uint8_t* PinEntries(axiom::TrlEntriesHandle handle) {
    return handle ? static_cast<uint8_t*>(rinne_pin_and_translate_v14(
                        axiom::TrlEntriesRuntimeHandle(handle)))
                  : nullptr;
}
static inline void ReleaseEntries(axiom::TrlEntriesHandle handle) {
    if (handle) rinne_release_v14(axiom::TrlEntriesRuntimeHandle(handle));
}

// Debug validation (env AXIOM_TRLMAP_VALIDATE=1): recount the structural
// invariant — popcount(bitmap) == number of continuation=1 entries — at the
// end of a mutation, while its chunk lock is still held. Aborts on the first
// violation, naming the mutating operation; the corrupting op is unambiguous
// because the check runs inside the same critical section as the mutation.
static bool TrlValidateEnabled(const axiom::DiagnosticContext& diagnostics) {
    static const bool enabled = [&] {
        const char* v = std::getenv("AXIOM_TRLMAP_VALIDATE");
        const bool on = v != nullptr && v[0] == '1';
        // ANNOUNCE IT. A clean run with validation on and a clean run with validation
        // silently off are byte-identical in the log, so without this line "validated
        // clean" is an unfalsifiable claim -- exactly the trap that let the six existing
        // check sites sit disabled through the failure they were written to catch.
        diagnostics.Log(axiom::LogLevel::Info, "routing", [&](std::ostream& log) {
            axiom::DiagnosticPrintf(log, "[trl-validate] structural validation %s\n",
                         on ? "ENABLED (popcount(bitmap) == continuation-ones, per mutation)"
                            : "disabled (set AXIOM_TRLMAP_VALIDATE=1)");
        });
        return on;
    }();
    return enabled;
}

static bool ParallelExactRetirementEnabled(const axiom::DiagnosticContext& diagnostics) {
    static const bool enabled = [&] {
        const char* v = std::getenv("AXIOM_TRLMAP_PARALLEL_REMOVE");
        const bool on = v == nullptr || v[0] != '0';
        diagnostics.Log(axiom::LogLevel::Info, "routing", [&](std::ostream& log) {
            axiom::DiagnosticPrintf(log, "[trl-retire] parallel exact retirement %s\n",
                         on ? "enabled" : "disabled");
        });
        return on;
    }();
    return enabled;
}

// Returns true when consistent. On violation, prints and returns false so the
// call site can add operation-specific forensics before aborting.
static bool ValidateChunkLocked(const axiom::Chunk& chunk, uint32_t bpe, const char* op, uint64_t chunkIdx,
                                const axiom::DiagnosticContext& diagnostics) {
    if (!TrlValidateEnabled(diagnostics)) return true;
    uint32_t bitmapOnes = 0;
    for (size_t i = 0; i < axiom::kTrlChunkBitmapBytes; i++)
        bitmapOnes += static_cast<uint32_t>(__builtin_popcount(chunk.bitmap[i]));
    uint32_t contOnes = 0;
    if (chunk.elementCount > 0 && chunk.entries_handle != 0) {
        uint8_t* arr = PinEntries(chunk.entries_handle);
        for (uint32_t j = 0; j < chunk.elementCount; j++) {
            size_t ebo = static_cast<size_t>(j) * bpe;
            contOnes += (arr[ebo / 8] >> (ebo % 8)) & 1u;
        }
        ReleaseEntries(chunk.entries_handle);
    }
    if (bitmapOnes != contOnes) {
        diagnostics.Log(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
            axiom::DiagnosticPrintf(log,
                         "[trl-validate] STRUCTURE VIOLATION at %s: chunk %llu elementCount %u "
                         "bitmapOnes %u contOnes %u\n",
                         op, static_cast<unsigned long long>(chunkIdx), chunk.elementCount,
                         bitmapOnes, contOnes);
        });
        return false;
    }
    return true;
}

// RAII pin for a locked access window in which the handle does NOT change
// (reads and in-place mutations only — no hrealloc while in scope).
namespace {
class ChunkReadLock {
public:
    ~ChunkReadLock() { Reset(); }
    ChunkReadLock() = default;
    ChunkReadLock(const ChunkReadLock&) = delete;
    ChunkReadLock& operator=(const ChunkReadLock&) = delete;
    void Lock(std::atomic<uint8_t>* locks, uint64_t index) {
        LockChunkAt(locks, index);
        locks_ = locks;
        index_ = index;
    }
    void Reset() noexcept {
        if (locks_) UnlockChunkAt(locks_, index_);
        locks_ = nullptr;
    }
private:
    std::atomic<uint8_t>* locks_ = nullptr;
    uint64_t index_ = 0;
};
struct EntriesPin {
    axiom::TrlEntriesHandle h;
    uint8_t* ptr;
    explicit EntriesPin(axiom::TrlEntriesHandle handle)
        : h(handle), ptr(PinEntries(handle)) {}
    ~EntriesPin() { ReleaseEntries(h); }
    EntriesPin(const EntriesPin&) = delete;
    EntriesPin& operator=(const EntriesPin&) = delete;
};
}  // namespace

// Helper function to count set bits in a byte (popcount)
static inline int PopCount8(uint8_t b) {
    return __builtin_popcount(b);
}

// Helper function to round up to nearest multiple of 16
static inline size_t RoundUpTo16(size_t size) {
    return (size + 15) & ~15;
}

// Helper function to round up to nearest multiple of 4
static inline uint32_t RoundUpTo4(uint32_t count) {
    return (count + 3) & ~3;
}

// Helper function to calculate byte allocation size from element count and bits per entry
static inline size_t CalculateAllocationSize(uint32_t elementCount, uint32_t bitsPerEntry) {
    uint32_t capElementCount = RoundUpTo4(elementCount);
    return (capElementCount * bitsPerEntry + 7) / 8;
}

// Packed entry capacity used for heap sizing: empty-but-allocated chunk matches initial malloc (4 slots).
static inline uint32_t ElementCapForHeap(uint32_t elementCount) {
    return elementCount == 0 ? 4u : RoundUpTo4(elementCount);
}

// malloc/realloc size: logical packed bytes rounded up to 16 (fewer realloc crossings; aligns with allocators).
static inline size_t HeapAllocationSize(uint32_t elementCount, uint32_t bitsPerEntry) {
    return RoundUpTo16(CalculateAllocationSize(ElementCapForHeap(elementCount), bitsPerEntry));
}

static uint64_t LazyWidenParentTransientUpperBound(
    uint32_t entries, uint32_t bits_per_entry, uint64_t fanout) {
    if (entries == 0) return 0;
    if (bits_per_entry == 0 || fanout == 0 ||
        entries > (UINT64_MAX - 7u) / bits_per_entry) {
        return UINT64_MAX;
    }
    auto saturated_add = [](uint64_t a, uint64_t b) {
        return a > UINT64_MAX - b ? UINT64_MAX : a + b;
    };
    auto saturated_mul = [](uint64_t a, uint64_t b) {
        return a != 0 && b > UINT64_MAX / a ? UINT64_MAX : a * b;
    };
    const uint64_t packed_bits =
        static_cast<uint64_t>(entries) * bits_per_entry;
    const uint64_t packed_bytes =
        packed_bits / 8u + static_cast<uint64_t>((packed_bits & 7u) != 0);
    const uint64_t children = std::min<uint64_t>(entries, fanout);
    const uint64_t heap_rounding =
        (static_cast<uint64_t>(bits_per_entry) * 3u + 7u) / 8u + 16u;
    const uint64_t requested_payload = saturated_add(
        packed_bytes, saturated_mul(children, heap_rounding));
    uint64_t payload = UINT64_MAX;
    if (requested_payload <= (UINT64_MAX - 15u) / 17u) {
        // Conservative pooled-allocation class rounding plus the active TRL
        // allocator's handle slot (zero in direct-malloc A/B mode) for every
        // nonempty successor child.
        payload = (requested_payload * 17u + 15u) / 16u;
        payload = saturated_add(payload, saturated_mul(
            children, axiom::TrlEntriesHandleSlotBytes()));
    }
    const uint64_t fixed_metadata =
        kMaxLazyWidenFanout * (sizeof(uint32_t) + sizeof(uint16_t));
    const uint64_t child_descriptors = saturated_mul(children, 32u);
    // SplitRepackWidenedChunk allocates only max_run entries, but charging the
    // whole parent makes this an upper bound without an extra decoding pass.
    const uint64_t run_order =
        saturated_mul(entries, sizeof(uint32_t));
    return saturated_add(
        payload,
        saturated_add(fixed_metadata,
                      saturated_add(child_descriptors, run_order)));
}

static uint64_t MigrationTransientLimitBytes(uint64_t population) {
    // Retain the existing minimum and one-bit-per-live-route allowance.
    constexpr uint64_t kMigrationTransientMinimumBytes = 8ULL << 20;
    return std::max<uint64_t>(
        kMigrationTransientMinimumBytes,
        population / 8u + static_cast<uint64_t>((population & 7u) != 0));
}

// Give buffer capacity back after removals (chunk lock held, NO pin held on
// entry). Without this, chunks retain their PEAK allocation forever — a level
// drained by compaction keeps a full fill-cycle of dead buffer (measured: 25.6
// bits/key allocated vs ~12 packed at 800k). Shrinks only below half capacity
// (hysteresis) so boundary oscillation never churns. Rinne frees the old block
// inline; frontier-tail decommit then returns the pages — this is the
// allocator's reclamation path doing its job on the read-optimized side.
static bool TrlShrinkEntriesDisabled() {
    // Diagnostic gate: AXIOM_NO_SHRINK=1 disables removal-path shrinking to
    // isolate allocator interactions (churn SIGSEGV bisection).
    static const bool disabled = [] {
        const char* v = std::getenv("AXIOM_NO_SHRINK");
        return v != nullptr && v[0] == '1';
    }();
    return disabled;
}

static void MaybeShrinkChunkEntries(axiom::Chunk& chunk, uint32_t bitsPerEntry,
                                    bool exact = false) {
    if (TrlShrinkEntriesDisabled()) return;
    if (chunk.entries_handle == 0) return;
    // Zero entries own no payload. Keeping the allocator's four-entry minimum
    // here creates one tiny allocation per emptied chunk and violates the
    // migration ownership invariant (an old segment can be logically retired
    // yet still contain thousands of empty handles). Release it outright.
    if (chunk.elementCount == 0) {
        axiom::TrlEntriesFree(chunk.entries_handle);
        TrlStoreEntriesHandle(chunk, 0);
        axiom::TrlChunkSetEntriesCapacity(chunk, 0);
        return;
    }
    const size_t needed = HeapAllocationSize(chunk.elementCount, bitsPerEntry);
    const size_t current = axiom::TrlChunkEntriesCapacity(chunk);
    if (current == 0 || needed >= current) return;
    if (!exact && needed >= current / 2) return;
    uint64_t newHandle = axiom::TrlEntriesRealloc(chunk.entries_handle, needed);
    if (newHandle == 0) return;  // shrink failure keeps the old buffer — harmless
    TrlStoreEntriesHandle(chunk, newHandle);
    axiom::TrlChunkSetEntriesCapacity(chunk, needed);
}

// First allocation for a chunk's entries buffer: same as HeapAllocationSize(0, bitsPerEntry).
static inline size_t InitialChunkEntriesHeapSize(uint32_t bitsPerEntry) {
    return HeapAllocationSize(0, bitsPerEntry);
}

static inline double H2(double p) {
    if (p <= 0.0 || p >= 1.0) return 0.0;
    return -(p * std::log2(p) + (1.0 - p) * std::log2(1.0 - p));
}

// Helper function to read big-endian uint16
static inline uint16_t ReadUint16BE(const uint8_t* data) {
    return (static_cast<uint16_t>(data[0]) << 8) | static_cast<uint16_t>(data[1]);
}

// Helper function to write big-endian uint16
static inline void WriteUint16BE(uint8_t* data, uint16_t value) {
    data[0] = static_cast<uint8_t>(value >> 8);
    data[1] = static_cast<uint8_t>(value & 0xFF);
}

// Chunk serialization: [chunk_idx:8 LE][bits_per_entry:1][element_count:4 LE][bitmap: kTrlChunkBitmapBytes][payload]
constexpr size_t TRLMAP_CHUNK_HEADER_SIZE = 8 + 1 + 4;

// Checkpoint file: version 1 header 21 bytes, then batches (9-byte prefix + k chunk records).
constexpr uint16_t CHECKPOINT_VERSION = 1;
constexpr size_t CHECKPOINT_HEADER_SIZE = 21;
constexpr size_t CHECKPOINT_BATCH_PREFIX_SIZE = 9;
constexpr size_t CHECKPOINT_LAST_ID_OFFSET = 10;

// Layout metadata log: append-only records capturing the TRLMap level layout.
// This is separate from checkpoints; it is the durable history of layout epochs.
constexpr uint64_t TRLMETA_MAGIC = 0x4154454D4C5254ULL; // "TRL META" (byte pattern)
constexpr uint32_t TRLMETA_VERSION = 1;

static inline void WriteUint64LE(uint8_t* p, uint64_t v) {
    for (int i = 0; i < 8; i++) { p[i] = static_cast<uint8_t>(v >> (i * 8)); }
}
static inline void WriteUint32LE(uint8_t* p, uint32_t v) {
    for (int i = 0; i < 4; i++) { p[i] = static_cast<uint8_t>(v >> (i * 8)); }
}
static inline void WriteUint16LE(uint8_t* p, uint16_t v) {
    p[0] = static_cast<uint8_t>(v); p[1] = static_cast<uint8_t>(v >> 8);
}
static inline uint64_t ReadUint64LE(const uint8_t* p) {
    uint64_t v = 0;
    for (int i = 0; i < 8; i++) { v |= static_cast<uint64_t>(p[i]) << (i * 8); }
    return v;
}
static inline uint32_t ReadUint32LE(const uint8_t* p) {
    uint32_t v = 0;
    for (int i = 0; i < 4; i++) { v |= static_cast<uint32_t>(p[i]) << (i * 8); }
    return v;
}
static inline uint16_t ReadUint16LE(const uint8_t* p) {
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

static inline uint32_t Fnv1a32(const uint8_t* data, size_t len) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < len; i++) {
        h ^= static_cast<uint32_t>(data[i]);
        h *= 16777619u;
    }
    return h;
}

static uint64_t ParseTrlmapFileNumber(const std::string& path) {
    if (path.size() > 4096) return 0;  // guard against huge/corrupt paths
    try {
        std::string stem = std::filesystem::path(path).filename().stem().string();
        if (stem.size() != 16) return 0;
        return std::strtoull(stem.c_str(), nullptr, 16);
    } catch (const std::length_error&) {
        return 0;
    }
}

// Parse bucket number from .trl filename stem "bucket-N-XXXX". Returns false on parse error.
static bool ParseTrlFilenameBucket(const std::string& path, uint16_t* out_bucket) {
    if (path.size() > 4096) return false;
    try {
        std::string stem = std::filesystem::path(path).filename().stem().string();
        size_t d1 = stem.find('-');
        if (d1 == std::string::npos) return false;
        size_t d2 = stem.find('-', d1 + 1);
        if (d2 == std::string::npos) return false;
        *out_bucket = static_cast<uint16_t>(std::stoull(stem.substr(d1 + 1, d2 - d1 - 1)));
        return true;
    } catch (...) {
        return false;
    }
}

static bool ParseTrlFilenameSstable(const std::string& path, uint64_t* out_sstable) {
    if (path.size() > 4096) return false;
    try {
        const std::string stem = std::filesystem::path(path).filename().stem().string();
        const size_t dash = stem.rfind('-');
        if (dash == std::string::npos || dash + 1 == stem.size()) return false;
        *out_sstable = std::stoull(stem.substr(dash + 1), nullptr, 16);
        return true;
    } catch (...) {
        return false;
    }
}

namespace axiom {

static int ComputeGlobalContractK(uint64_t distinct_hashes, double query_p);

static DebugFlightRecorder g_trl_flight(192);

static void RecordTrlEvent(DebugFlightKind kind,
                           std::initializer_list<uint64_t> fields = {}) {
    static const bool enabled = [] {
        const char* value = std::getenv("AXIOM_READ_FAILURE_FLIGHT");
        return value != nullptr && value[0] == '1';
    }();
    if (!enabled) return;
    g_trl_flight.Record(kind, fields);
}

static inline uint8_t BitsNeededForRangeInclusive(uint16_t minV, uint16_t maxV) {
    if (maxV < minV) return 0;
    const uint32_t n = static_cast<uint32_t>(maxV - minV) + 1u;
    // bits = ceil(log2(n)), with n in [1, 65536]
    uint8_t bits = 0;
    uint32_t v = n - 1u;
    while (v > 0) {
        bits++;
        v >>= 1u;
    }
    return bits;
}

static inline bool IsPowerOfTwoU64(uint64_t x) {
    return x != 0 && (x & (x - 1)) == 0;
}

static inline uint8_t Log2Pow2U64(uint64_t x) {
    // x must be a power-of-two and non-zero.
    return static_cast<uint8_t>(63u - static_cast<uint32_t>(__builtin_clzll(x)));
}

static inline uint64_t ExtractLookahead(uint64_t hash, uint8_t bitSpacePower, uint8_t lookaheadBits, uint64_t lookaheadConsumed) {
    const uint32_t laEff =
        (lookaheadConsumed >= static_cast<uint64_t>(lookaheadBits))
            ? 0u
            : (static_cast<uint32_t>(lookaheadBits) - static_cast<uint32_t>(lookaheadConsumed));
    if (laEff == 0) return 0;
    return (hash >> (64 - bitSpacePower - laEff)) & ((1ULL << laEff) - 1ULL);
}

TRLMap::TRLMap(uint64_t bitSpaceSize, uint8_t lookaheadBits, uint8_t valueBits,
               size_t persistenceWriterCount, const std::string& trlmapDir,
               bool enableCheckpointWorker, double replayTargetFpr,
               uint32_t regenerationKeffFloor, size_t replayPipelineBytes,
               DiagnosticContext diagnostics, IoRetryContext* owner)
    : diagnostics_(diagnostics), io_retry_owner_(owner), lookaheadConsumed_(0),
      trlmap_dir_(trlmapDir),
      replay_target_fpr_(replayTargetFpr),
      replay_pipeline_bytes_(replayPipelineBytes),
      enable_checkpoint_worker_(enableCheckpointWorker),
      persistence_sequence_(1),
      persistence_writer_count_(persistenceWriterCount),
      persistence_sem_count_(persistenceWriterCount) {
    DiagnosticScope constructor_diagnostics(diagnostics_.context());
    regeneration_keff_floor_.store(
        std::min<uint32_t>(regenerationKeffFloor, 64u),
        std::memory_order_relaxed);
    std::vector<LevelConfig> cfgs;
    const bool loaded_from_log = !trlmap_dir_.empty() && LoadLayoutFromLogIfPresent(&cfgs);
    if (loaded_from_log) {
        // Layout log is authoritative.
        // Runtime geometry is level-local and legitimately diverges while
        // levels regenerate at different times. The durable layout log can
        // therefore contain mixed K even though a brand-new caller-supplied
        // layout must start uniform.
        RebuildFromLevelConfigs(cfgs, /*enforce_uniform_k=*/false);
    } else {
        // Build from constructor inputs.
        LevelConfig c;
        if (!IsPowerOfTwoU64(bitSpaceSize)) {
            throw std::invalid_argument("TRLMap: bitSpaceSize must be a power-of-two");
        }
        c.bitSpacePower = Log2Pow2U64(bitSpaceSize);
        if (c.bitSpacePower < 10) {
            throw std::invalid_argument("TRLMap: bitSpacePower must be >= 10 (bitSpaceSize >= 1024)");
        }
        c.lookaheadBits = lookaheadBits;
        c.valueBits = valueBits;
        c.valueMin = 0;
        // Value range must fit the configured width (a full uint16 range with
        // valueBits < 16 fails construction validation).
        c.valueMax = (valueBits >= 16)
            ? std::numeric_limits<uint16_t>::max()
            : static_cast<uint16_t>((1u << valueBits) - 1u);
        cfgs.push_back(c);
        RebuildFromLevelConfigs(cfgs);
    }

    if (!trlmap_dir_.empty()) {
        // Only persist layout when we did not reconstruct from the log (first run / no log).
        if (!loaded_from_log) {
            try { AppendLayoutLogRecord(); }
            catch (...) {
                // Replay has not started: this newly built layout is empty,
                // and constructor failure does not invoke ~TRLMap.
                Layout* failed = layout_; layout_ = nullptr;
                FreeLayoutTables(failed); delete failed;
                throw;
            }
        }
        replay_ok_ = Replay();
    }
}

TRLMap::TRLMap(const std::vector<LevelConfig>& levels,
               size_t persistenceWriterCount,
               const std::string& trlmapDir,
               bool enableCheckpointWorker, double replayTargetFpr,
               uint32_t regenerationKeffFloor, size_t replayPipelineBytes,
               DiagnosticContext diagnostics, IoRetryContext* owner)
    : diagnostics_(diagnostics), io_retry_owner_(owner), lookaheadConsumed_(0),
      trlmap_dir_(trlmapDir),
      replay_target_fpr_(replayTargetFpr),
      replay_pipeline_bytes_(replayPipelineBytes),
      enable_checkpoint_worker_(enableCheckpointWorker),
      persistence_sequence_(1),
      persistence_writer_count_(persistenceWriterCount),
      persistence_sem_count_(persistenceWriterCount) {
    DiagnosticScope constructor_diagnostics(diagnostics_.context());
    regeneration_keff_floor_.store(
        std::min<uint32_t>(regenerationKeffFloor, 64u),
        std::memory_order_relaxed);
    // Segmented mode regardless of level count: a one-level segmented map is
    // valid (size-tiered growth appends deeper levels at runtime).
    multi_level_enabled_.store(true, std::memory_order_relaxed);
    std::vector<LevelConfig> cfgs;
    const bool loaded_from_log = !trlmap_dir_.empty() && LoadLayoutFromLogIfPresent(&cfgs);
    if (loaded_from_log) {
        RebuildFromLevelConfigs(cfgs, /*enforce_uniform_k=*/false);
    } else {
        RebuildFromLevelConfigs(levels);
    }

    if (!trlmap_dir_.empty()) {
        if (!loaded_from_log) {
            try { AppendLayoutLogRecord(); }
            catch (...) {
                // Replay has not started: this newly built layout is empty,
                // and constructor failure does not invoke ~TRLMap.
                Layout* failed = layout_; layout_ = nullptr;
                FreeLayoutTables(failed); delete failed;
                throw;
            }
        }
        replay_ok_ = Replay();
    }
}

void TRLMap::ResetLevelPackedEntryCountsForLayout(size_t num_levels) {
    level_packed_entry_counts_len_.store(num_levels, std::memory_order_relaxed);
    if (num_levels == 0) {
        level_packed_entry_counts_.reset();
        return;
    }
    // Fixed capacity (kTrlMaxLevels): the array is read/updated lock-free by
    // every insert and remove, so it must never move. Under C++17 the default
    // constructor of std::atomic<T> does NOT initialize its contained T;
    // explicitly zero every slot before any contract read. Contract decisions
    // must never depend on allocator contents in dormant level counters.
    level_packed_entry_counts_ = std::make_unique<std::atomic<uint64_t>[]>(kTrlMaxLevels);
    for (size_t i = 0; i < kTrlMaxLevels; ++i)
        level_packed_entry_counts_[i].store(0, std::memory_order_relaxed);
}

void TRLMap::RecountLevelPackedEntryCountsFromChunks(const Layout& lay) {
    for (size_t i = 0; i < level_packed_entry_counts_len_; ++i) {
        level_packed_entry_counts_[i].store(0, std::memory_order_relaxed);
    }
    for (size_t c = 0; c < lay.num_chunks; ++c) {
        Chunk* chunk = LoadLayoutChunk(lay, c);
        if (chunk == nullptr) continue;
        const uint32_t li = LevelForChunkIdx(lay.levels, c);
        const uint32_t cnt = chunk->elementCount;
        if (cnt != 0 && level_packed_entry_counts_ && li < level_packed_entry_counts_len_) {
            level_packed_entry_counts_[li].fetch_add(cnt, std::memory_order_relaxed);
        }
    }
}

uint64_t TRLMap::GetLevelPackedEntryCount(size_t level_index) const {
    if (!level_packed_entry_counts_ || level_index >= level_packed_entry_counts_len_) return 0;
    return level_packed_entry_counts_[level_index].load(std::memory_order_relaxed);
}

void TRLMap::UpdateDistinctHashRegister(uint64_t hash, uint32_t known_high_bits) {
    // Use the HIGH hash bits because .trl durability witnesses preserve a
    // high-bit prefix, not the low suffix. This makes restart reconstruction
    // possible without storing an extra full hash per route.
    const size_t index = static_cast<size_t>(
        hash >> (64 - kDistinctHllPrecision));
    const uint64_t remaining = hash << kDistinctHllPrecision;
    const uint32_t available = std::min<uint32_t>(
        64 - kDistinctHllPrecision,
        known_high_bits - kDistinctHllPrecision);
    // A truncated prefix cannot distinguish a longer zero run. Record the
    // conservative censored rank available+1 instead of mistaking the padded
    // low zeroes for real hash bits. With K chosen for a 5% query target, only
    // about 5% of registers are censored; the 3% population margin covers the
    // resulting small downward bias as well as HLL sampling error.
    const uint32_t raw_rank = remaining == 0
        ? 64 - kDistinctHllPrecision + 1
        : static_cast<uint32_t>(__builtin_clzll(remaining) + 1);
    const uint8_t rank = static_cast<uint8_t>(
        std::min<uint32_t>(raw_rank, available + 1));
    uint8_t old = distinct_hll_[index].load(std::memory_order_relaxed);
    while (old < rank &&
           !distinct_hll_[index].compare_exchange_weak(
               old, rank, std::memory_order_relaxed,
               std::memory_order_relaxed)) {}
}

void TRLMap::ObserveDistinctHashPrefix(uint64_t hash, uint32_t known_high_bits) {
    if (known_high_bits < kDistinctHllPrecision) return;
    UpdateDistinctHashRegister(hash, known_high_bits);
    distinct_hll_observations_.fetch_add(1, std::memory_order_relaxed);
}

void TRLMap::ObserveDistinctHashes(const uint64_t* hashes, size_t n) {
    if (hashes == nullptr || n == 0) return;
    // The counter is an empty-sketch check, not the cardinality estimator.
    // Publish its first increment after the first register update exactly as
    // the scalar path does: a concurrent geometry query must not see an empty
    // sketch until this entire batch finishes. Every register still receives
    // the identical rank/CAS update, in the same order and with the same
    // relaxed atomic semantics. Only the shared counter's remaining RMWs are
    // coalesced; its exact final observation count (including repeats) is kept.
    ObserveDistinctHashPrefix(hashes[0], 64);
    for (size_t i = 1; i < n; ++i)
        UpdateDistinctHashRegister(hashes[i], 64);
    if (n > 1)
        distinct_hll_observations_.fetch_add(
            static_cast<uint64_t>(n - 1), std::memory_order_relaxed);
}

uint64_t TRLMap::GetDistinctHashEstimate() const {
    if (distinct_hll_observations_.load(std::memory_order_relaxed) == 0) return 0;
    constexpr double m = static_cast<double>(kDistinctHllRegisters);
    const double alpha = 0.7213 / (1.0 + 1.079 / m);
    double inverse_sum = 0.0;
    uint64_t zeroes = 0;
    for (const auto& reg : distinct_hll_) {
        const uint8_t rank = reg.load(std::memory_order_relaxed);
        inverse_sum += std::ldexp(1.0, -static_cast<int>(rank));
        if (rank == 0) ++zeroes;
    }
    double estimate = alpha * m * m / inverse_sum;
    // HyperLogLog's linear-counting correction removes its small-cardinality
    // bias. At the populations that select production K, the raw estimator is
    // used and has 1.04/sqrt(m) ~= 0.81% standard error.
    if (estimate <= 2.5 * m && zeroes != 0)
        estimate = m * std::log(m / static_cast<double>(zeroes));
    if (!std::isfinite(estimate) || estimate <= 0.0) return 0;
    if (estimate >= static_cast<double>(UINT64_MAX)) return UINT64_MAX;
    return static_cast<uint64_t>(std::llround(estimate));
}

uint64_t TRLMap::GetTotalEntriesCapacityBytes() const {
    RcuReadGuard rcu;
    const Layout& lay = *rcu_dereference(layout_);
    uint64_t sum = 0;
    for (size_t c = 0; c < lay.num_chunks; ++c) {
        Chunk* chunk = LoadLayoutChunk(lay, c);
        if (chunk != nullptr) sum += TrlChunkEntriesCapacity(*chunk);
    }
    for (size_t li = 0; li < lay.levels.size(); ++li) {
        const auto* migration = MigrationForLevel(lay, li);
        if (migration != nullptr) {
            const LevelState& lv = migration->staging_levels[li];
            for (uint64_t local = 0; local < lv.chunkCount; ++local) {
                Chunk* chunk = LoadChunkAt(lv.storage->chunk_segs, local);
                if (chunk == nullptr) {
                    local = (((local >> kChunkSegLog2) + 1) << kChunkSegLog2) - 1;
                    continue;
                }
                sum += TrlChunkEntriesCapacity(*chunk);
            }
        }
    }
    return sum;
}

// Segment-materialization telemetry (see MemoryBreakdown in trl_map.h). Relaxed: these
// are rates for a design decision, never read for correctness.
static std::atomic<uint64_t> g_seg_allocs{0}, g_seg_frees{0}, g_layout_rebuilds{0},
                             g_release_calls{0}, g_release_skipped{0};

TRLMap::MemoryBreakdown TRLMap::GetMemoryBreakdown() const {
    MemoryBreakdown mb;
    mb.lazy_widen_drain_limit_bytes =
        lazy_widen_drain_limit_bytes_.load(std::memory_order_relaxed);
    mb.lazy_widen_drain_peak_bytes =
        lazy_widen_drain_peak_bytes_.load(std::memory_order_relaxed);
    mb.lazy_widen_drain_max_parent_bytes =
        lazy_widen_drain_max_parent_bytes_.load(std::memory_order_relaxed);
    mb.lazy_widen_drain_deferrals =
        lazy_widen_drain_deferrals_.load(std::memory_order_relaxed);
    const int64_t duplicate_entries =
        transient_duplicate_entries_.load(std::memory_order_relaxed);
    mb.duplicate_entries = duplicate_entries > 0
        ? static_cast<uint64_t>(duplicate_entries) : 0;
    // Which attached segments actually hold data. attached_segs - useful_segs is exactly
    // what lazy materialization would never have allocated.
    RcuReadGuard rcu;
    const Layout& lay = *rcu_dereference(layout_);
    mb.seg_bytes = sizeof(Chunk) * kChunksPerSeg;
    std::unordered_set<const LevelStorage*> accounted_storages;
    const auto account_storage = [&](const LevelStorage& storage) {
        if (!accounted_storages.insert(&storage).second) return;
        const uint64_t directory_requested =
            storage.num_segs * sizeof(Chunk*);
        const TrlMallocFootprint directory = TrlAllocationFootprint(
            storage.chunk_segs, directory_requested);
        mb.chunk_directory_requested_bytes += directory_requested;
        mb.chunk_directory_allocation_bytes += directory.allocation_bytes;
        mb.chunk_directory_allocator_overhead_bytes += directory.overhead_bytes;

        const uint64_t locks_requested =
            storage.num_chunks * sizeof(std::atomic<uint8_t>);
        const TrlMallocFootprint locks = TrlAllocationFootprint(
            storage.lock_bitmap, locks_requested);
        mb.lock_bytes += locks_requested;
        mb.lock_allocation_bytes += locks.allocation_bytes;
        mb.lock_allocator_overhead_bytes += locks.overhead_bytes;
    };
    // Walk-race detector: the walk covers old then staging, not atomically. A
    // chunk the migration flips in between is counted on BOTH sides. Capture
    // the flip counter across the whole walk; a nonzero delta labels this
    // sample an upper bound (mig_flips_walk bounds the double-counted chunks).
    const auto total_flips = [&] {
        uint64_t result = 0;
        for (const auto& level : lay.levels)
            if (level.migration != nullptr)
                result += level.migration->flips.load(std::memory_order_relaxed);
        return result;
    };
    const uint64_t flips_before = total_flips();
    // Read each attached segment once. The previous walk resolved a global
    // chunk index back to its already-known level for every chunk, then made
    // a second full pass just to count useful segments. At billions of routes
    // that diagnostic RCU section delayed real segment reclamation. Retain
    // one acquired segment pointer for its complete scan: a concurrent detach
    // may remove the directory entry, but this RCU guard keeps the segment
    // resident until every field below has been accounted for.
    const auto scan_level = [&](const LevelState& lv, uint64_t chunks) {
        MemoryBreakdown::Level result;
        result.nominal_chunks = lv.chunkCount;
        for (size_t s = 0; s < lv.storage->num_segs; ++s) {
            const Chunk* seg = LoadChunkSegment(lv.storage->chunk_segs, s);
            if (seg == nullptr) continue;
            ++mb.attached_segs;
            mb.chunk_segment_allocation_bytes += mb.seg_bytes;
            const uint64_t base = static_cast<uint64_t>(s) * kChunksPerSeg;
            const size_t limit = static_cast<size_t>(std::min<uint64_t>(
                kChunksPerSeg, chunks - std::min(chunks, base)));
            bool useful = false;
            for (size_t i = 0; i < limit; ++i) {
                const Chunk& ch = seg[i];
                const uint32_t count = TrlLoadElementCountUnlocked(ch);
                useful |= count != 0;
                if (count == 0) result.empty_table_bytes += sizeof(Chunk);
                result.entries += count;
                result.cap_entry_bytes += TrlChunkEntriesCapacityUnlocked(ch);
                result.used_entry_bytes +=
                    (static_cast<uint64_t>(count) * lv.bitsPerEntry + 7) / 8;
            }
            result.attached_chunks += limit;
            if (useful) ++mb.useful_segs;
        }
        result.table_bytes = result.attached_chunks * sizeof(Chunk);
        return result;
    };
    uint64_t attached_total = 0;
    for (size_t level_idx = 0; level_idx < lay.levels.size(); ++level_idx) {
        const auto& lv = lay.levels[level_idx];
        account_storage(*lv.storage);
        const uint64_t chunks = std::min<uint64_t>(
            lv.chunkCount, lay.num_chunks - std::min<uint64_t>(
                lay.num_chunks, lv.baseChunk));
        MemoryBreakdown::Level L = scan_level(lv, chunks);
        L.retiring = level_idx < retiring_level_refs_.size() &&
            retiring_level_refs_[level_idx].load(std::memory_order_relaxed) != 0;
        attached_total += L.attached_chunks;
        mb.entries += L.entries;
        mb.buffer_cap_bytes += L.cap_entry_bytes;
        mb.buffer_used_bytes += L.used_entry_bytes;
        mb.main_table_bytes += L.table_bytes;
        mb.empty_table_bytes += L.empty_table_bytes;
        if (L.retiring) {
            mb.retiring_entries += L.entries;
            mb.retiring_buffer_cap_bytes += L.cap_entry_bytes;
            mb.retiring_buffer_used_bytes += L.used_entry_bytes;
            mb.retiring_table_bytes += L.table_bytes;
            mb.retiring_empty_table_bytes += L.empty_table_bytes;
        }
        mb.levels.push_back(L);
    }
    mb.live_entries = mb.entries;
    mb.live_buffer_cap_bytes = mb.buffer_cap_bytes;
    mb.live_buffer_used_bytes = mb.buffer_used_bytes;
    // MIGRATION STAGING SIDE. A migration's destination is real resident
    // memory -- its segment skeleton plus every entry buffer the copy has
    // filled -- and the loop frees+zeroes each OLD chunk under its lock the
    // moment it is copied, so old and staging sums are disjoint: walking both
    // counts every entry and byte exactly once (modulo the O(chunks in
    // flight) transient). Walking only the published layout UNDERSTATED both
    // sides mid-migration -- MEASURED at 200M, a sample mid-narrow read 51.7M
    // entries / 83 MB while ~200M entries' routing sat in staging, invisible.
    // That hid exactly the instant a migration doubles the skeleton, which is
    // where a real bpe-AND-bytes excursion would live.
    for (const auto& level : lay.levels) {
        if (level.migration == nullptr) continue;
        const MigrationState& mig = *level.migration;
        const uint64_t entries_before_staging = mb.entries;
        const uint64_t cap_before_staging = mb.buffer_cap_bytes;
        const uint64_t used_before_staging = mb.buffer_used_bytes;
        uint64_t staging_attached_chunks = 0;
        for (size_t li = 0; li < mig.staging_levels.size(); ++li) {
            const auto& lv = mig.staging_levels[li];
            if (li != mig.modified_level) continue;
            account_storage(*lv.storage);
            const auto staging = scan_level(lv, lv.chunkCount);
            staging_attached_chunks += staging.attached_chunks;
            mb.empty_table_bytes += staging.empty_table_bytes;
            mb.entries += staging.entries;
            mb.buffer_cap_bytes += staging.cap_entry_bytes;
            mb.buffer_used_bytes += staging.used_entry_bytes;
        }
        attached_total += staging_attached_chunks;
        mb.migrating = true;
        mb.staging_entries += mb.entries - entries_before_staging;
        mb.staging_buffer_cap_bytes += mb.buffer_cap_bytes - cap_before_staging;
        mb.staging_buffer_used_bytes += mb.buffer_used_bytes - used_before_staging;
        mb.staging_table_bytes += staging_attached_chunks * sizeof(Chunk);
        const uint64_t authority_requested =
            mig.old_num_chunks * sizeof(std::atomic<uint8_t>);
        mb.migration_authority_requested_bytes += authority_requested;
        const TrlMallocFootprint authority = TrlAllocationFootprint(
            mig.old_chunk_valid, authority_requested);
        mb.migration_authority_allocation_bytes += authority.allocation_bytes;
        mb.migration_authority_allocator_overhead_bytes +=
            authority.overhead_bytes;
        const uint64_t retirement_requested =
            mig.old_num_segments * sizeof(std::atomic<uint16_t>);
        mb.migration_retirement_requested_bytes += retirement_requested;
        const TrlMallocFootprint retirement = TrlAllocationFootprint(
            mig.old_segment_remaining,
            retirement_requested);
        mb.migration_retirement_allocation_bytes +=
            retirement.allocation_bytes;
        mb.migration_retirement_allocator_overhead_bytes +=
            retirement.overhead_bytes;
        mb.migration_old_segments_detached +=
            mig.old_segments_detached.load(std::memory_order_relaxed);
        mb.migration_old_segment_bytes_detached =
            mb.migration_old_segments_detached * mb.seg_bytes;
    }
    mb.seg_allocs      = g_seg_allocs.load(std::memory_order_relaxed);
    mb.seg_frees       = g_seg_frees.load(std::memory_order_relaxed);
    mb.layout_rebuilds = g_layout_rebuilds.load(std::memory_order_relaxed);
    mb.release_calls   = g_release_calls.load(std::memory_order_relaxed);
    mb.release_skipped = g_release_skipped.load(std::memory_order_relaxed);
    mb.table_bytes = attached_total * sizeof(Chunk);
    const uint64_t seg_covered = mb.attached_segs * kChunksPerSeg;
    mb.seg_slack_bytes =
        seg_covered > attached_total ? (seg_covered - attached_total) * sizeof(Chunk) : 0;
    mb.chunk_segment_requested_bytes = mb.attached_segs * mb.seg_bytes;
    mb.topology_malloc_allocation_bytes =
        mb.chunk_directory_allocation_bytes + mb.lock_allocation_bytes +
        mb.migration_authority_allocation_bytes +
        mb.migration_retirement_allocation_bytes;
    mb.topology_allocation_bytes =
        mb.chunk_segment_allocation_bytes +
        mb.topology_malloc_allocation_bytes;
    if (mb.migrating) {
        mb.mig_flips_walk =
            total_flips() - flips_before;
    }
    return mb;
}

void TRLMap::AdjustTransientDuplicateEntries(int64_t delta) {
    transient_duplicate_entries_.fetch_add(delta, std::memory_order_relaxed);
}

void TRLMap::AdjustRetiringLevel(uint32_t level_idx, int delta) {
    if (level_idx >= retiring_level_refs_.size() || delta == 0) return;
    if (delta > 0) {
        retiring_level_refs_[level_idx].fetch_add(static_cast<uint32_t>(delta),
                                                   std::memory_order_relaxed);
        return;
    }
    const uint32_t amount = static_cast<uint32_t>(-delta);
    const uint32_t old = retiring_level_refs_[level_idx].fetch_sub(
        amount, std::memory_order_relaxed);
    if (old < amount) {
        LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
            log << "[TRLMap] FATAL: retiring-level ref underflow level="
                      << level_idx << " old=" << old << " delta=" << delta << std::endl;
        });
        std::abort();
    }
}

uint64_t TRLMap::GetLevelEntriesCapacityBytes(size_t level_index) const {
    RcuReadGuard rcu;
    const Layout& lay = *rcu_dereference(layout_);
    if (level_index >= lay.levels.size()) return 0;
    const auto& ll = lay.levels[level_index];
    uint64_t sum = 0;
    for (uint64_t c = ll.baseChunk; c < ll.baseChunk + ll.chunkCount && c < lay.num_chunks; ++c) {
        Chunk* chunk = LoadLayoutChunk(lay, c);
        if (chunk != nullptr) sum += TrlChunkEntriesCapacity(*chunk);
    }
    return sum;
}

void TRLMap::StopLevelLoadWorkers() {
    level_load_stop_.store(true, std::memory_order_release);
    if (level_load_thread_.joinable()) {
        level_load_thread_.join();
    }
    level_load_stop_.store(false, std::memory_order_relaxed);
}

TRLMap::~TRLMap() {
    try {
        StopLevelLoadWorkers();
    } catch (const std::exception& e) {
        LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
            log << "EXCEPTION in StopLevelLoadWorkers: " << e.what() << std::endl;
        });
    }
    try {
        StopCheckpointWorker();
    } catch (const std::exception& e) {
        LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
            log << "EXCEPTION in StopCheckpointWorker: " << e.what() << std::endl;
        });
    }
    try {
        if (!trlmap_dir_.empty() && !l0_log_buffer_.empty()) {
            int fd = EnsureL0LogFile();
            if (fd >= 0) {
                FlushL0LogBuffer(fd, false);
            }
        }
    } catch (const std::exception& e) {
        LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
            log << "EXCEPTION in L0 flush: " << e.what() << std::endl;
        });
    }
    try {
        if (current_l0_log_fd_ >= 0) {
            axiom::storage::close(current_l0_log_fd_);
        }
        if (current_chk_fd_ >= 0) {
            axiom::storage::close(current_chk_fd_);
        }
    } catch (const std::exception& e) {
        LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
            log << "EXCEPTION closing fds: " << e.what() << std::endl;
        });
    }
    try {
        // Destruction contract: no reader threads exist (workers are joined
        // above), so the snapshot can be torn down with plain accesses.
        Layout* lay = layout_;
        layout_ = nullptr;
        if (lay != nullptr) {
            if (!HasMigrations(*lay))
                FreeLayoutEntriesInAllocationOrder(lay, diagnostics_.context());
            for (auto& level : lay->levels) {
                if (level.migration == nullptr) continue;
                UnregisterMigrationTransient(*level.migration);
                FreeMigrationState(level.migration);
                delete level.migration;
                level.migration = nullptr;
            }
            FreeLayoutTables(lay);
            delete lay;
        }
    } catch (const std::exception& e) {
        LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
            log << "EXCEPTION freeing layout snapshot: " << e.what() << std::endl;
        });
    }
}

uint64_t TRLMap::ChunkIndex(uint64_t hash) {
    return hash >> kTrlSlotsPerChunkLog2;
}

uint64_t TRLMap::BitOffset(uint64_t hash) {
    return hash & (kTrlSlotsPerChunk - 1ULL);
}

uint64_t TRLMap::EstimateMultiLevelTotalBits(const std::vector<LevelConfig>& levels,
                                             const std::vector<uint64_t>& numEntriesPerLevel) {
    if (levels.size() != numEntriesPerLevel.size()) {
        throw std::invalid_argument(
            "TRLMap::EstimateMultiLevelTotalBits: levels and numEntriesPerLevel size mismatch");
    }
    uint64_t total = 0;
    for (size_t i = 0; i < levels.size(); ++i) {
        const unsigned bsp = levels[i].bitSpacePower;
        total += 1ULL << bsp;
        if (bsp >= 2) {
            total += 1ULL << (bsp - 2);
        }
        const uint64_t entryWidth =
            1ULL + static_cast<uint64_t>(levels[i].lookaheadBits) +
            static_cast<uint64_t>(levels[i].valueBits);
        total += numEntriesPerLevel[i] * entryWidth;
    }
    return total;
}

namespace {

bool LoadLevelsFromJsonPathForEstimate(const std::string& path,
                                       std::vector<TRLMap::LevelConfig>* out_levels,
                                       std::vector<uint32_t>* out_weights) {
    axiom::storage::ifstream f(path);
    if (!f.is_open()) return false;
    nlohmann::json j;
    try {
        f >> j;
    } catch (...) {
        return false;
    }
    if (!j.contains("levels") || !j["levels"].is_array() || j["levels"].empty()) return false;
    out_levels->clear();
    out_weights->clear();
    for (const auto& item : j["levels"]) {
        TRLMap::LevelConfig c;
        c.bitSpacePower = static_cast<uint8_t>(item.at("bitSpacePower").get<int>());
        c.lookaheadBits = static_cast<uint8_t>(item.at("lookaheadBits").get<int>());
        if (item.contains("valueBits") && !item["valueBits"].is_null())
            c.valueBits = static_cast<uint8_t>(item.at("valueBits").get<int>());
        else
            c.valueBits = 0;
        c.valueMin = static_cast<uint16_t>(item.at("valueMin").get<int>());
        c.valueMax = static_cast<uint16_t>(item.at("valueMax").get<int>());
        out_levels->push_back(c);
    }
    if (j.contains("weights") && j["weights"].is_array()) {
        for (const auto& w : j["weights"]) {
            if (!w.is_number_unsigned() && !w.is_number_integer()) return false;
            int wi = w.get<int>();
            if (wi < 0) return false;
            out_weights->push_back(static_cast<uint32_t>(wi));
        }
        if (out_weights->size() != out_levels->size()) return false;
    } else {
        out_weights->assign(out_levels->size(), 1u);
    }
    return true;
}

// Split `total` across levels by integer weights; counts sum exactly to `total` (largest remainder).
std::vector<uint64_t> DistributeElementsByWeights(uint64_t total,
                                                  const std::vector<uint32_t>& weights) {
    uint64_t sum_w = 0;
    for (uint32_t w : weights) sum_w += static_cast<uint64_t>(w);
    if (sum_w == 0) {
        throw std::invalid_argument("TRLMap: weights sum to zero");
    }
    const size_t n = weights.size();
    std::vector<uint64_t> counts(n, 0);
    std::vector<uint64_t> remainders(n, 0);
    const uint64_t t = total % sum_w;
    const uint64_t base = total / sum_w;
    uint64_t sum_counts = 0;
    for (size_t i = 0; i < n; ++i) {
        const uint64_t wi = static_cast<uint64_t>(weights[i]);
        counts[i] = base * wi + (t * wi) / sum_w;
        remainders[i] = (t * wi) % sum_w;
        sum_counts += counts[i];
    }
    uint64_t leftover = total - sum_counts;
    std::vector<size_t> order(n);
    std::iota(order.begin(), order.end(), 0);
    std::sort(order.begin(), order.end(), [&](size_t a, size_t b) {
        if (remainders[a] != remainders[b]) return remainders[a] > remainders[b];
        return a < b;
    });
    for (uint64_t k = 0; k < leftover; ++k) {
        counts[order[k]]++;
    }
    return counts;
}

void LoadJsonDistributeForEstimate(const std::string& levels_json_path,
                                 uint64_t total_elements,
                                 std::vector<TRLMap::LevelConfig>* out_levels,
                                 std::vector<uint64_t>* out_per_level_elements) {
    std::vector<uint32_t> weights;
    if (!LoadLevelsFromJsonPathForEstimate(levels_json_path, out_levels, &weights)) {
        throw std::invalid_argument(
            "TRLMap: failed to load or parse levels JSON for estimate: " + levels_json_path);
    }
    *out_per_level_elements = DistributeElementsByWeights(total_elements, weights);
}

}  // namespace

uint64_t TRLMap::EstimateMultiLevelTotalBitsFromLevelsJson(const std::string& levels_json_path,
                                                           uint64_t total_elements) {
    std::vector<LevelConfig> levels;
    std::vector<uint64_t> per_level;
    LoadJsonDistributeForEstimate(levels_json_path, total_elements, &levels, &per_level);
    return EstimateMultiLevelTotalBits(levels, per_level);
}

TRLMap::MultiLevelChunkLoadEstimate TRLMap::EstimateMultiLevelChunkLoad(
    const std::vector<LevelConfig>& levels,
    const std::vector<uint64_t>& numEntriesPerLevel) {
    if (levels.size() != numEntriesPerLevel.size()) {
        throw std::invalid_argument(
            "TRLMap::EstimateMultiLevelChunkLoad: levels and numEntriesPerLevel size mismatch");
    }
    MultiLevelChunkLoadEstimate out;
    out.total_chunks = 0;
    out.total_elements = 0;
    out.per_level.reserve(levels.size());
    for (size_t i = 0; i < levels.size(); ++i) {
        const unsigned bsp = levels[i].bitSpacePower;
        if (bsp >= 64) {
            throw std::invalid_argument("TRLMap::EstimateMultiLevelChunkLoad: bitSpacePower must be < 64");
        }
        const uint64_t num_slots = 1ULL << bsp;
        const uint64_t num_chunks =
            (num_slots + kTrlSlotsPerChunk - 1ULL) / kTrlSlotsPerChunk;
        const uint64_t ne = numEntriesPerLevel[i];
        LevelChunkLoadEstimate row;
        row.num_slots = num_slots;
        row.num_chunks = num_chunks;
        row.num_elements = ne;
        row.avg_elements_per_chunk =
            num_chunks > 0 ? static_cast<double>(ne) / static_cast<double>(num_chunks) : 0.0;
        out.per_level.push_back(row);
        out.total_chunks += num_chunks;
        out.total_elements += ne;
    }
    out.global_avg_elements_per_chunk =
        out.total_chunks > 0
            ? static_cast<double>(out.total_elements) / static_cast<double>(out.total_chunks)
            : 0.0;
    return out;
}

TRLMap::MultiLevelChunkLoadEstimate TRLMap::EstimateMultiLevelChunkLoadFromLevelsJson(
    const std::string& levels_json_path,
    uint64_t total_elements) {
    std::vector<LevelConfig> levels;
    std::vector<uint64_t> per_level;
    LoadJsonDistributeForEstimate(levels_json_path, total_elements, &levels, &per_level);
    return EstimateMultiLevelChunkLoad(levels, per_level);
}

uint64_t TRLMap::HashKey(const uint8_t* key, size_t keyLen) const {
    // Use XXH3_64bits for fast, high-quality hashing
    return XXH3_64bits(key, keyLen);
}

// Helper function to compute GCD (Greatest Common Divisor)
static uint64_t GCD(uint64_t a, uint64_t b) {
    while (b != 0) {
        uint64_t temp = b;
        b = a % b;
        a = temp;
    }
    return a;
}

uint64_t TRLMap::LCM(uint64_t a, uint64_t b) {
    return (a / GCD(a, b)) * b;
}

std::vector<uint64_t> TRLMap::GenerateContinuationBitMask(uint32_t bitsPerEntry) {
    // bitsPerEntry: [continuation_bit][lookahead_bits][value_bits]
    uint64_t lcm = LCM(static_cast<uint64_t>(bitsPerEntry), 64);
    size_t numUint64Entries = static_cast<size_t>(lcm / 64);
    std::vector<uint64_t> mask(numUint64Entries, 0);
    uint8_t* maskBytes = reinterpret_cast<uint8_t*>(mask.data());
    size_t maskSizeBytes = numUint64Entries * 8;
    for (uint64_t pos = 0; pos < lcm; pos += bitsPerEntry) {
        size_t byteIdx = static_cast<size_t>(pos / 8);
        size_t bitIdx = static_cast<size_t>(pos % 8);
        if (byteIdx < maskSizeBytes) maskBytes[byteIdx] |= static_cast<uint8_t>(1U << bitIdx);
    }
    return mask;
}

uint32_t TRLMap::LevelForValue(const std::vector<LevelState>& levels, uint16_t value) const {
    if (!multi_level_enabled_ || levels.empty()) return 0;
    for (uint32_t i = 0; i < static_cast<uint32_t>(levels.size()); i++) {
        const auto& cfg = levels[i].cfg;
        if (value >= cfg.valueMin && value <= cfg.valueMax) return i;
    }
    // Default to last level if ranges are misconfigured.
    return static_cast<uint32_t>(levels.size() - 1);
}

uint32_t TRLMap::LevelForChunkIdx(const std::vector<LevelState>& levels, uint64_t chunkIdx) const {
    if (!multi_level_enabled_ || levels.empty()) return 0;
    // levels are append-only and non-overlapping; linear scan is fine for small #levels
    for (uint32_t i = 0; i < static_cast<uint32_t>(levels.size()); i++) {
        const auto& st = levels[i];
        if (chunkIdx >= st.baseChunk && chunkIdx < (st.baseChunk + st.chunkCount)) return i;
    }
    return static_cast<uint32_t>(levels.size() - 1);
}

uint64_t TRLMap::GlobalSlotForHashAndValueWithLevels(uint64_t hash, uint16_t value, const std::vector<LevelState>& levels,
                                                     uint32_t* out_level_idx, uint64_t* out_local_slot) const {
    // Route by the SAME level vector the slot is computed from (a snapshot's
    // levels) — never by a mutable member.
    const uint32_t li = LevelForValue(levels, value);
    if (out_level_idx) *out_level_idx = li;
    if (levels.size() <= 1) {
        uint64_t local = hash >> (64 - levels[0].cfg.bitSpacePower);
        if (out_local_slot) *out_local_slot = local;
        return local;
    }
    const auto& st = levels[li];
    uint64_t local = hash >> (64 - st.cfg.bitSpacePower);
    if (out_local_slot) *out_local_slot = local;
    return st.baseSlot + local;
}

void TRLMap::BuildLevelStatesFromConfigs(const std::vector<LevelConfig>& cfgs,
                                          std::vector<LevelState>* out_levels,
                                          uint64_t* out_bit_space_size,
                                          bool enforce_uniform_k) const {
    if (cfgs.empty()) {
        throw std::invalid_argument("TRLMap: rebuild requires at least one level");
    }
    out_levels->clear();
    const uint32_t expectedK =
        static_cast<uint32_t>(cfgs[0].bitSpacePower) + static_cast<uint32_t>(cfgs[0].lookaheadBits);

    uint64_t base = 0;
    for (size_t i = 0; i < cfgs.size(); i++) {
        LevelState st;
        st.cfg = cfgs[i];

        if (st.cfg.valueMax < st.cfg.valueMin) {
            throw std::invalid_argument("TRLMap: invalid value range (valueMax < valueMin)");
        }
        if (st.cfg.alt_width_active && !st.cfg.refresh_membership_valid) {
            throw std::invalid_argument("TRLMap: active refresh lacks explicit membership");
        }
        if (st.cfg.bitSpacePower < 10) {
            throw std::invalid_argument("TRLMap: bitSpacePower must be >= 10 for all levels");
        }
        const uint32_t k =
            static_cast<uint32_t>(st.cfg.bitSpacePower) + static_cast<uint32_t>(st.cfg.lookaheadBits);
        if (enforce_uniform_k && k != expectedK) {
            // Construction-time invariant only. At runtime, widening grows one
            // level's bsp while the lookahead FIELD stays constant (valid
            // widths tracked per value in the registry), so bsp+la legitimately
            // diverges across levels.
            throw std::invalid_argument("TRLMap: unified output space mismatch (bitSpacePower + lookaheadBits differs across levels)");
        }
        if (i > 0) {
            const auto& prev = cfgs[i - 1];
            // NON-OVERLAPPING is the real requirement -- it is what keeps LevelForValue's
            // linear scan unambiguous. ASCENDING-BY-LEVEL-INDEX is not required by anything:
            // audited, the only cross-level value comparisons in this file are this check
            // and AddLevel's append guard; LevelForValue scans explicit ranges, and the
            // width registry, value_widths sizing, serialization and the k_t regrade all
            // work strictly within one level's own range. Demanding ascending order made an
            // in-place generation flip inexpressible (swapping an adjacent ascending pair
            // always yields a descending one), which is a real capability lost for tidiness.
            (void)prev;
            for (size_t j = 0; j < i; ++j) {
                const auto& other = cfgs[j];
                if (st.cfg.valueMin <= other.valueMax && other.valueMin <= st.cfg.valueMax) {
                    throw std::invalid_argument("TRLMap: value ranges must be non-overlapping");
                }
            }
        }
        if (st.cfg.valueBits == 0) {
            st.cfg.valueBits = BitsNeededForRangeInclusive(st.cfg.valueMin, st.cfg.valueMax);
        } else {
            const uint8_t needed = BitsNeededForRangeInclusive(st.cfg.valueMin, st.cfg.valueMax);
            if (st.cfg.valueBits < needed) {
                throw std::invalid_argument("TRLMap: valueBits is insufficient for the configured value range");
            }
        }

        st.baseSlot = base;
        st.slotCount = (st.cfg.bitSpacePower >= 64) ? 0 : (1ULL << st.cfg.bitSpacePower);
        st.baseChunk = st.baseSlot / kTrlSlotsPerChunk;
        st.chunkCount = st.slotCount / kTrlSlotsPerChunk;
        st.bitsPerEntry = 1u + static_cast<uint32_t>(st.cfg.lookaheadBits) + static_cast<uint32_t>(st.cfg.valueBits);
        st.continuationBitMask = GenerateContinuationBitMask(st.bitsPerEntry);
        // Width registry starts degenerate: every value at the full field
        // width (== cfg.lookaheadBits). Widen/replenish adjust per value.
        st.value_widths.assign(
            static_cast<size_t>(st.cfg.valueMax - st.cfg.valueMin) + 1,
            st.cfg.lookaheadBits);
        out_levels->push_back(std::move(st));
        base += st.slotCount;
    }
    *out_bit_space_size = base;

    // Refresh the .trl segment hash width for the widest K in this layout. Every
    // layout -- initial, rebuilt, and the staging build of a migration that may
    // later abort -- passes through here, and the update is a monotone max, so an
    // abort or a narrow can only leave the width too wide (wasted bytes) and never
    // too narrow (a widened removal alias net). Segments already on disk keep
    // whatever width they were stamped with; the leading width byte carries it.
    {
        uint32_t maxK = 0;
        for (const auto& c : cfgs) {
            maxK = std::max(maxK, static_cast<uint32_t>(c.bitSpacePower) +
                                      static_cast<uint32_t>(c.lookaheadBits));
        }
        uint32_t want = (maxK + 8u + 7u) & ~7u;   // one whole spare byte past K
        if (want < 24u) want = 24u;               // floor: never pay less than 3 bytes
        if (want > 64u) want = 64u;
        uint8_t prev = trl_segment_hash_bits_.load(std::memory_order_relaxed);
        while (want > prev &&
               !trl_segment_hash_bits_.compare_exchange_weak(
                   prev, static_cast<uint8_t>(want), std::memory_order_relaxed)) {
        }
    }
}

void TRLMap::RebuildFromLevelConfigs(const std::vector<LevelConfig>& cfgs,
                                     bool enforce_uniform_k) {
    if (cfgs.empty()) {
        throw std::invalid_argument("TRLMap: rebuild requires at least one level");
    }

    // Sticky: segmented mode is set by the vector constructor (even with one
    // level — deeper levels may be appended later via AddLevel) or by a
    // multi-level config; it never turns off.
    if (cfgs.size() > 1)
        multi_level_enabled_.store(true, std::memory_order_release);

    std::vector<LevelState> levels;
    uint64_t bit_space_size = 0;
    BuildLevelStatesFromConfigs(cfgs, &levels, &bit_space_size,
                                enforce_uniform_k);

    ResetLevelPackedEntryCountsForLayout(levels.size());

    Layout* fresh = BuildLayoutOrThrow(std::move(levels), bit_space_size);

    // Construction path only (no concurrent readers exist yet): plain swap,
    // free any previous snapshot directly.
    for (auto& word : read_suppressed_value_words_)
        word.store(0, std::memory_order_relaxed);
    for (const auto& level : fresh->levels)
        SeedValueReadSuppression(level.cfg);
    Layout* old = layout_;
    layout_ = fresh;
    if (old != nullptr) {
        FreeLayoutTables(old);
        delete old;
    }
}

TRLMap::Layout* TRLMap::BuildLayoutOrThrow(std::vector<LevelState> levels, uint64_t bit_space_size) {
    const size_t num_chunks =
        static_cast<size_t>((bit_space_size + kTrlSlotsPerChunk - 1) / kTrlSlotsPerChunk);
    if (num_chunks == 0) {
        throw std::invalid_argument("TRLMap: layout has zero chunks");
    }

    auto lay = std::make_unique<Layout>();
    for (LevelState& lv : levels) {
        lv.storage = BuildLevelStorageOrThrow(static_cast<size_t>(lv.chunkCount));
    }
    lay->levels = std::move(levels);
    lay->num_chunks = num_chunks;
    lay->bit_space_size = bit_space_size;
    return lay.release();
}

std::shared_ptr<TRLMap::LevelStorage> TRLMap::BuildLevelStorageOrThrow(size_t num_chunks) {
    auto storage = std::make_shared<LevelStorage>();
    storage->num_chunks = num_chunks;
    storage->lock_bitmap = static_cast<std::atomic<uint8_t>*>(
        std::malloc(sizeof(std::atomic<uint8_t>) * num_chunks));
    if (storage->lock_bitmap == nullptr) throw std::bad_alloc();
    for (size_t i = 0; i < num_chunks; ++i)
        new (&storage->lock_bitmap[i]) std::atomic<uint8_t>(0);
    storage->chunk_segs = AllocChunkSegs(num_chunks, &storage->num_segs);
    if (storage->chunk_segs == nullptr) throw std::bad_alloc();
    return storage;
}

TRLMap::LevelStorage::~LevelStorage() {
    TRLMap::FreeChunkSegs(chunk_segs, num_segs);
    if (lock_bitmap != nullptr) {
        for (size_t i = 0; i < num_chunks; ++i) lock_bitmap[i].~atomic();
        std::free(lock_bitmap);
    }
}

void TRLMap::LockLayoutChunk(const Layout& lay, uint64_t chunk_idx) {
    const uint32_t li = LevelForChunkIdxStatic(lay.levels, chunk_idx);
    LockLevelChunk(lay.levels[li], chunk_idx);
}

bool TRLMap::TryLockLayoutChunk(const Layout& lay, uint64_t chunk_idx) {
    const uint32_t li = LevelForChunkIdxStatic(lay.levels, chunk_idx);
    const LevelState& level = lay.levels[li];
    uint8_t expected = 0;
    return level.storage->lock_bitmap[chunk_idx - level.baseChunk].compare_exchange_strong(
        expected, 1, std::memory_order_acquire, std::memory_order_relaxed);
}

void TRLMap::LockLayoutChunkProfiled(
    const Layout& lay, uint64_t chunk_idx,
    PublishedChunkLockStats* stats) {
    const uint32_t li = LevelForChunkIdxStatic(lay.levels, chunk_idx);
    LockLevelChunkProfiled(lay.levels[li], chunk_idx, stats);
}

void TRLMap::LockLevelChunk(const LevelState& level, uint64_t chunk_idx) {
    LockChunkAt(level.storage->lock_bitmap, chunk_idx - level.baseChunk);
}

void TRLMap::LockLevelChunkProfiled(
    const LevelState& level, uint64_t chunk_idx,
    PublishedChunkLockStats* stats) {
    if (stats != nullptr) ++stats->acquisitions;
    LockChunkAt(level.storage->lock_bitmap, chunk_idx - level.baseChunk,
                stats != nullptr ? &stats->contended : nullptr,
                stats != nullptr ? &stats->wait_ns : nullptr);
}

void TRLMap::UnlockLayoutChunk(const Layout& lay, uint64_t chunk_idx) {
    const uint32_t li = LevelForChunkIdxStatic(lay.levels, chunk_idx);
    UnlockLevelChunk(lay.levels[li], chunk_idx);
}

bool TRLMap::LayoutChunkSegmentAttached(const Layout& lay, uint64_t chunk_idx) {
    const uint32_t li = LevelForChunkIdxStatic(lay.levels, chunk_idx);
    return LevelChunkSegmentAttached(lay.levels[li], chunk_idx);
}

void TRLMap::UnlockLevelChunk(const LevelState& level, uint64_t chunk_idx) {
    UnlockChunkAt(level.storage->lock_bitmap, chunk_idx - level.baseChunk);
}

bool TRLMap::LevelChunkSegmentAttached(const LevelState& level,
                                       uint64_t chunk_idx) {
    return LoadChunkSegment(
               level.storage->chunk_segs,
               (chunk_idx - level.baseChunk) >> kChunkSegLog2) != nullptr;
}

Chunk* TRLMap::LoadLevelChunk(const LevelState& level, uint64_t chunk_idx) {
    return LoadChunkAt(level.storage->chunk_segs, chunk_idx - level.baseChunk);
}

Chunk& TRLMap::LevelChunkAt(const LevelState& level, uint64_t chunk_idx) {
    return SegAt(level.storage->chunk_segs, chunk_idx - level.baseChunk);
}

Chunk* TRLMap::EnsureLevelSegment(const LevelState& level,
                                  uint64_t chunk_idx) {
    return AttachSegmentIn(level.storage->chunk_segs,
                           chunk_idx - level.baseChunk,
                           seg_attach_mutex_);
}

void TRLMap::LockStagingChunk(const MigrationState& mig, uint64_t chunk_idx) {
    const uint32_t li = LevelForChunkIdxStatic(mig.staging_levels, chunk_idx);
    const LevelState& lv = mig.staging_levels[li];
    LockChunkAt(lv.storage->lock_bitmap, chunk_idx - lv.baseChunk);
}

void TRLMap::UnlockStagingChunk(const MigrationState& mig, uint64_t chunk_idx) {
    const uint32_t li = LevelForChunkIdxStatic(mig.staging_levels, chunk_idx);
    const LevelState& lv = mig.staging_levels[li];
    UnlockChunkAt(lv.storage->lock_bitmap, chunk_idx - lv.baseChunk);
}

Chunk* TRLMap::AttachSegmentIn(Chunk** segs, uint64_t cidx, std::mutex& guard) {
    const uint64_t si = cidx >> kChunkSegLog2;
    Chunk** slot = &segs[si];
    Chunk* cur = __atomic_load_n(slot, __ATOMIC_ACQUIRE);
    if (cur != nullptr) return cur;                       // fast path: already attached
    std::lock_guard<std::mutex> lock(guard);
    cur = __atomic_load_n(slot, __ATOMIC_ACQUIRE);
    if (cur != nullptr) return cur;                       // lost the race, fine
    Chunk* fresh = AllocChunkSegment();
    if (fresh == nullptr) return nullptr;                 // caller falls back loudly
    // Release store: readers that see the pointer must see constructed Chunks.
    __atomic_store_n(slot, fresh, __ATOMIC_RELEASE);
    g_seg_allocs.fetch_add(1, std::memory_order_relaxed);
    return fresh;
}

Chunk* TRLMap::AllocChunkSegment() {
    constexpr size_t bytes = sizeof(Chunk) * kChunksPerSeg;
    static_assert(bytes % 4096 == 0,
                  "TRL chunk segments must occupy complete pages");
    void* mapping = ::mmap(nullptr, bytes, PROT_READ | PROT_WRITE,
                           MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (mapping == MAP_FAILED) return nullptr;
    NameAnonymousVma(mapping, bytes, "axiom-trl-topology");
    Chunk* segment = static_cast<Chunk*>(mapping);
    for (size_t i = 0; i < kChunksPerSeg; ++i) new (&segment[i]) Chunk();
    return segment;
}

void TRLMap::FreeChunkSegment(Chunk* segment) noexcept {
    if (segment == nullptr) return;
    for (size_t i = 0; i < kChunksPerSeg; ++i) segment[i].~Chunk();
    constexpr size_t bytes = sizeof(Chunk) * kChunksPerSeg;
    (void)::munmap(segment, bytes);
}

Chunk* TRLMap::EnsureSegment(const Layout& lay, uint64_t cidx) {
    const uint32_t li = LevelForChunkIdxStatic(lay.levels, cidx);
    const LevelState& lv = lay.levels[li];
    return AttachSegmentIn(lv.storage->chunk_segs, cidx - lv.baseChunk,
                           seg_attach_mutex_);
}

Chunk* TRLMap::EnsureStagingSegment(const MigrationState& mig, uint64_t cidx) {
    const uint32_t li = LevelForChunkIdxStatic(mig.staging_levels, cidx);
    const LevelState& lv = mig.staging_levels[li];
    return AttachSegmentIn(lv.storage->chunk_segs, cidx - lv.baseChunk,
                           seg_attach_mutex_);
}

Chunk& TRLMap::StagingChunkForWrite(const MigrationState& mig, uint64_t cidx) {
    if (EnsureStagingSegment(mig, cidx) == nullptr) {
        // A silent drop here is permanent route loss with no invariant to catch it, which is
        // precisely how the v1 release race hid. Fail loudly instead.
        LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
            axiom::DiagnosticPrintf(log, "[trlmap] FATAL: cannot attach staging segment for chunk %llu\n",
                         static_cast<unsigned long long>(cidx));
        });
        std::abort();
    }
    return StagingChunkAt(mig, cidx);
}

Chunk** TRLMap::AllocChunkSegs(size_t num_chunks, size_t* num_segs_out) {
    const size_t num_segs = (num_chunks + kChunksPerSeg - 1) >> kChunkSegLog2;
    Chunk** segs = static_cast<Chunk**>(std::calloc(num_segs, sizeof(Chunk*)));
    if (segs == nullptr) return nullptr;
    // LAZY: page table only. Segments attach on first write (AttachSegmentIn). The page
    // table itself is 8 B per 4096 chunks -- 590 KB of Chunk storage per pointer -- so it
    // is free to size for the full space.
    if (LazySegmentsEnabled()) {
        *num_segs_out = num_segs;
        return segs;
    }
    for (size_t s = 0; s < num_segs; ++s) {
        segs[s] = AllocChunkSegment();
        if (segs[s] == nullptr) {
            FreeChunkSegs(segs, s);
            return nullptr;
        }
    }
    g_seg_allocs.fetch_add(num_segs, std::memory_order_relaxed);
    *num_segs_out = num_segs;
    return segs;
}

void TRLMap::FreeChunkSegs(Chunk** segs, size_t num_segs) {
    if (segs == nullptr) return;
    for (size_t s = 0; s < num_segs; ++s) {
        if (segs[s] == nullptr) continue;
        FreeChunkSegment(segs[s]);
    }
    std::free(segs);
}

bool TRLMap::CompleteMigrationChunkStorageRelease(
    const Layout& lay, MigrationState* mig, uint64_t old_chunk_idx) {
    if (mig == nullptr || mig->old_segment_remaining == nullptr ||
        !MigrationTracks(lay, mig, old_chunk_idx)) {
        std::abort();
    }
    const size_t local = static_cast<size_t>(
        old_chunk_idx - lay.levels[mig->modified_level].baseChunk);
    const size_t segment = local >> kChunkSegLog2;
    if (segment >= mig->old_num_segments) std::abort();
    const uint16_t before =
        mig->old_segment_remaining[segment].fetch_sub(
            1, std::memory_order_acq_rel);
    if (before == 0) std::abort();
    return before == 1;
}

void TRLMap::CollectCompletedMigrationSegments(
    MigrationState* mig, std::vector<Chunk*>* victims) {
    if (mig == nullptr || victims == nullptr ||
        mig->old_segment_remaining == nullptr || !mig->old_storage) {
        return;
    }
    LevelStorage& storage = *mig->old_storage;
    if (mig->old_num_segments > storage.num_segs) std::abort();
    size_t ready = 0;
    for (size_t segment = 0; segment < mig->old_num_segments; ++segment) {
        if (mig->old_segment_remaining[segment].load(
                std::memory_order_acquire) == 0 &&
            LoadChunkSegment(storage.chunk_segs, segment) != nullptr) {
            ++ready;
        }
    }
    // Allocate retirement bookkeeping before detaching any storage. A failed
    // reserve leaves every segment owned by the published layout and retryable.
    const size_t limit = victims->size() + ready;
    victims->reserve(limit);
    for (size_t segment = 0; segment < mig->old_num_segments; ++segment) {
        // Concurrent parents can finish after the count above. Leave their
        // segments attached until the next collection rather than allocating
        // after an exchange has transferred ownership.
        if (victims->size() == limit) break;
        if (mig->old_segment_remaining[segment].load(
                std::memory_order_acquire) != 0) {
            continue;
        }
        Chunk* detached = __atomic_exchange_n(
            &storage.chunk_segs[segment], nullptr, __ATOMIC_ACQ_REL);
        if (detached == nullptr) continue;
        victims->push_back(detached);
        mig->old_segments_detached.fetch_add(1, std::memory_order_relaxed);
    }
}

size_t TRLMap::ReclaimCompletedMigrationSegments() {
    std::vector<Chunk*> victims;
    const auto reclaim = [&] {
        if (victims.empty()) return;
        // A reader may have retained an old segment before its exchange.
        // Both ordinary completion and failed collection leave their RCU
        // read-side section before waiting for these detached owners.
        TrlSynchronizeRcu();
        g_seg_frees.fetch_add(victims.size(), std::memory_order_relaxed);
        for (Chunk* segment : victims) FreeChunkSegment(segment);
    };
    try {
        // Keep both the currently published snapshot and its MigrationState
        // alive while zero-count segments are detached. The directory uses an
        // atomic exchange, so concurrent reclaimers cannot own the same map.
        RcuReadGuard rcu;
        Layout* lay = rcu_dereference(layout_);
        if (lay == nullptr) return 0;
        for (const auto& level : lay->levels)
            CollectCompletedMigrationSegments(level.migration, &victims);
    } catch (...) {
        // A later level's bookkeeping allocation can fail after earlier
        // levels transferred segments into victims. The RCU guard above has
        // unwound: free exactly those owners, preserving attached segments
        // and the caller's existing retry/terminal policy.
        reclaim();
        throw;
    }
    reclaim();
    return victims.size();
}

void TRLMap::FreeLayoutEntriesInAllocationOrder(
    Layout* lay, const DiagnosticContext& diagnostics) noexcept {
#ifndef AXIOM_TRLMAP_MALLOC_ENTRIES
    // Terminal-only: the destructor has joined workers and has no readers.
    // Shared physical stores and unfinished migration retain ordinary frees.
    // Reuse at most the established one-bit-per-entry transient allowance;
    // no pipeline loan, future reservation or per-key resident index is added.
    const auto visit = [lay](const auto& function) {
        for (const auto& level : lay->levels) {
            if (!level.storage || level.storage.use_count() != 1) continue;
            const auto& storage = *level.storage;
            for (size_t s = 0; s < storage.num_segs; ++s) {
                Chunk* segment = storage.chunk_segs[s];
                if (!segment) continue;
                for (size_t i = 0; i < kChunksPerSeg; ++i)
                    if (segment[i].entries_handle) function(segment[i]);
            }
        }
    };
    size_t handles = 0;
    uint64_t entries = 0;
    bool overflow = false;
    visit([&](Chunk& chunk) {
        if (handles == SIZE_MAX || chunk.elementCount > UINT64_MAX - entries) overflow = true;
        else { ++handles; entries += chunk.elementCount; }
    });
    const uint64_t budget = entries / 8;
    if (overflow || !handles || handles > budget / sizeof(rinne_free_item)) return;
    const long native_page = ::sysconf(_SC_PAGESIZE);
    if (native_page <= 0) return;
    const size_t page = static_cast<size_t>(native_page);
    if (handles > (SIZE_MAX - (page - 1)) / sizeof(rinne_free_item)) return;
    const size_t bytes = ((handles * sizeof(rinne_free_item) + page - 1) / page) * page;
    if (bytes > budget) return;
    void* memory = ::mmap(nullptr, bytes, PROT_READ | PROT_WRITE,
                          MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (memory == MAP_FAILED) return; // Nothing changed; normal Chunk frees remain valid.
    NameAnonymousVma(memory, bytes, "axiom-trl-retirement");
    auto* items = static_cast<rinne_free_item*>(memory);
    size_t count = 0;
    visit([&](Chunk& chunk) {
        ::new (&items[count++]) rinne_free_item{
            TrlEntriesRuntimeHandle(chunk.entries_handle), 0, &chunk.entries_handle};
    });
    rinne_prepare_frees(items, count);
    for (size_t i = 0; i < count; ++i) {
        // Clear the owning reference immediately before its ordinary free:
        // no retired Chunk can later free a recycled handle belonging elsewhere.
        *static_cast<TrlEntriesHandle*>(items[i].context) = 0;
        rinne_hfree(items[i].handle);
    }
    (void)::munmap(memory, bytes);
    if (PhaseTrace::Enabled())
        diagnostics.Log(axiom::LogLevel::Info, "routing", [&](std::ostream& log) {
            axiom::DiagnosticPrintf(log, "[trlmap-retirement] handles=%zu entries=%llu scratch_bytes=%zu budget_bytes=%llu\n",
                         handles, static_cast<unsigned long long>(entries), bytes,
                         static_cast<unsigned long long>(budget));
        });
#else
    (void)lay;
    (void)diagnostics;
#endif
}

void TRLMap::FreeLayoutTables(Layout* lay) noexcept {
    if (lay != nullptr) lay->levels.clear();
}

void TRLMap::FreeMigrationState(MigrationState* mig) noexcept {
    if (mig == nullptr) return;
    mig->staging_levels.clear();
    if (mig->old_chunk_valid != nullptr) {
        for (size_t i = 0; i < mig->old_num_chunks; ++i) {
            mig->old_chunk_valid[i].~atomic();
        }
        std::free(mig->old_chunk_valid);
        mig->old_chunk_valid = nullptr;
    }
    if (mig->old_segment_remaining != nullptr) {
        for (size_t i = 0; i < mig->old_num_segments; ++i) {
            mig->old_segment_remaining[i].~atomic();
        }
        std::free(mig->old_segment_remaining);
        mig->old_segment_remaining = nullptr;
    }
    mig->old_num_segments = 0;
    mig->old_storage.reset();
}

bool TRLMap::LoadLayoutFromLogIfPresent(std::vector<LevelConfig>* out_levels) {
    if (trlmap_dir_.empty()) return false;
    if (trlmap_dir_.size() > 4096)
        FailIoTerminal(ENAMETOOLONG, "trl-layout-path", io_retry_owner_);
    std::error_code ec;
    storage::fs::create_directories(trlmap_dir_, ec);
    if (ec) FailIoTerminal(ec.value(), "trl-layout-directory", io_retry_owner_);
    const std::string path = trlmap_dir_ + "/trlmap_layout.log";
    int fd = storage::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        const int error = errno;
        if (error == ENOENT) return false;
        FailIoTerminal(error, "trl-layout-open", io_retry_owner_);
    }
    detail::StorageFdGuard file(fd);
    // Short reads are not evidence of EOF; only an actual zero read permits
    // incomplete-tail repair. A transport error must preserve every byte.
    const auto read_exact = [&](void* destination, size_t size) {
        size_t done = 0;
        while (done != size) {
            const ssize_t n = storage::read(fd, static_cast<char*>(destination) + done, size - done);
            if (n < 0 && errno == EINTR) continue;
            if (n < 0) FailIoTerminal(errno, "trl-layout-read", io_retry_owner_);
            if (n == 0) break;
            done += static_cast<size_t>(n);
        }
        return done;
    };
    bool found = false, truncated = false;
    uint64_t best_epoch = 0, best_lookahead_consumed = 0;
    off_t valid_end = 0;
    std::vector<LevelConfig> best_cfgs;
    while (true) {
        uint8_t hdr[8 + 4 + 4 + 8 + 8 + 4];
        const size_t header_bytes = read_exact(hdr, sizeof(hdr));
        if (header_bytes == 0) break;
        if (header_bytes != sizeof(hdr)) { truncated = true; break; }
        const uint64_t magic = ReadUint64LE(hdr);
        const uint32_t ver = ReadUint32LE(hdr + 8);
        const uint32_t rec_len = ReadUint32LE(hdr + 12);
        const uint64_t epoch = ReadUint64LE(hdr + 16);
        const uint64_t la_consumed = ReadUint64LE(hdr + 24);
        const uint32_t level_count = ReadUint32LE(hdr + 32);
        constexpr size_t per = 1 + 1 + 1 + 2 + 2;
        // Validate the complete fixed header before allocating its bounded
        // payload. Invalid complete records are corruption, never torn tails.
        if (magic != TRLMETA_MAGIC || ver != TRLMETA_VERSION ||
            level_count == 0 || level_count > 1024 ||
            rec_len != sizeof(hdr) + size_t{level_count} * per + 4)
            FailIoTerminal(EILSEQ, "trl-layout-header", io_retry_owner_);
        const size_t payload_len = size_t{level_count} * per;
        std::vector<uint8_t> record(sizeof(hdr) + payload_len);
        std::memcpy(record.data(), hdr, sizeof(hdr));
        if (read_exact(record.data() + sizeof(hdr), payload_len) != payload_len) {
            truncated = true; break;
        }
        uint8_t checksum[4];
        if (read_exact(checksum, sizeof(checksum)) != sizeof(checksum)) { truncated = true; break; }
        if (Fnv1a32(record.data(), record.size()) != ReadUint32LE(checksum))
            FailIoTerminal(EILSEQ, "trl-layout-checksum", io_retry_owner_);
        std::vector<LevelConfig> decoded;
        decoded.reserve(level_count);
        for (uint32_t i = 0; i < level_count; ++i) {
            const auto* encoded = record.data() + sizeof(hdr) + size_t{i} * per;
            LevelConfig c;
            c.bitSpacePower = encoded[0]; c.lookaheadBits = encoded[1]; c.valueBits = encoded[2];
            c.valueMin = ReadUint16LE(encoded + 3); c.valueMax = ReadUint16LE(encoded + 5);
            decoded.push_back(c);
        }
        if (valid_end > std::numeric_limits<off_t>::max() - static_cast<off_t>(rec_len))
            FailIoTerminal(EOVERFLOW, "trl-layout-offset", io_retry_owner_);
        valid_end += static_cast<off_t>(rec_len);
        if (!found || epoch >= best_epoch) {
            found = true; best_epoch = epoch; best_lookahead_consumed = la_consumed;
            best_cfgs = std::move(decoded);
        }
    }
    const int read_fd = fd; fd = -1;
    if (storage::close(read_fd) != 0)
        FailIoTerminal(errno, "trl-layout-read-close", io_retry_owner_);
    if (found) {
        // A checksum-valid prefix must also describe constructible geometry
        // before a later EOF tail can be removed. Reuse the existing config
        // validator; these temporary states own no chunk mappings or routes.
        std::vector<LevelState> checked;
        uint64_t slots = 0;
        try { BuildLevelStatesFromConfigs(best_cfgs, &checked, &slots, false); }
        catch (const std::invalid_argument&) {
            FailIoTerminal(EILSEQ, "trl-layout-config", io_retry_owner_);
        }
        if (slots == 0 || best_cfgs.size() > kTrlMaxLevels)
            FailIoTerminal(EILSEQ, "trl-layout-config", io_retry_owner_);
    }
    if (truncated) {
        // Only a validated prefix followed by proved EOF can be repaired. A
        // failed first record supplies no geometry authority to recover from.
        if (!found) FailIoTerminal(EILSEQ, "trl-layout-missing-prefix", io_retry_owner_);
        fd = storage::open(path.c_str(), O_WRONLY | O_CLOEXEC);
        if (fd < 0) FailIoTerminal(errno, "trl-layout-repair-open", io_retry_owner_);
        if (storage::ftruncate(fd, valid_end) != 0)
            FailIoTerminal(errno, "trl-layout-repair-truncate", io_retry_owner_);
        // The filename is unchanged; fsync persists both truncation and inode
        // length. Do not retry a possibly consumed writeback error in place.
        if (storage::fsync(fd) != 0)
            FailIoTerminal(errno, "trl-layout-repair-sync", io_retry_owner_);
        const int repaired_fd = fd; fd = -1;
        if (storage::close(repaired_fd) != 0)
            FailIoTerminal(errno, "trl-layout-repair-close", io_retry_owner_);
    }
    if (!found) return false;
    layout_epoch_ = best_epoch;
    lookaheadConsumed_ = best_lookahead_consumed;
    durable_tail_level_keff_ = static_cast<uint32_t>(best_cfgs.back().bitSpacePower) +
        static_cast<uint32_t>(best_cfgs.back().lookaheadBits);
    if (out_levels) *out_levels = std::move(best_cfgs);
    return true;
}

std::vector<uint8_t> TRLMap::EncodeLayoutLogRecord(uint64_t epoch, const Layout& layout) const {
    const size_t per = 1 + 1 + 1 + 2 + 2; // bsp, la, vb, vmin, vmax
    std::vector<uint8_t> payload;
    uint32_t level_count = 0;
    {
        level_count = static_cast<uint32_t>(layout.levels.size());
        if (level_count == 0) return {};
        payload.resize(static_cast<size_t>(level_count) * per);
        size_t off = 0;
        for (uint32_t i = 0; i < level_count; i++) {
            const auto& c = layout.levels[i].cfg;
            payload[off + 0] = c.bitSpacePower;
            payload[off + 1] = c.lookaheadBits;
            payload[off + 2] = c.valueBits;
            WriteUint16LE(payload.data() + off + 3, c.valueMin);
            WriteUint16LE(payload.data() + off + 5, c.valueMax);
            off += per;
        }
    }

    const uint32_t rec_len = static_cast<uint32_t>((8 + 4 + 4 + 8 + 8 + 4) + payload.size() + 4);
    uint8_t hdr[8 + 4 + 4 + 8 + 8 + 4];
    WriteUint64LE(hdr, TRLMETA_MAGIC);
    WriteUint32LE(hdr + 8, TRLMETA_VERSION);
    WriteUint32LE(hdr + 12, rec_len);
    WriteUint64LE(hdr + 16, epoch);
    WriteUint64LE(hdr + 24, lookaheadConsumed_);
    WriteUint32LE(hdr + 32, level_count);

    std::vector<uint8_t> chk_buf(sizeof(hdr) + payload.size());
    std::memcpy(chk_buf.data(), hdr, sizeof(hdr));
    if (!payload.empty()) std::memcpy(chk_buf.data() + sizeof(hdr), payload.data(), payload.size());
    const uint32_t chk = Fnv1a32(chk_buf.data(), chk_buf.size());
    const size_t end = chk_buf.size(); chk_buf.resize(end + 4);
    WriteUint32LE(chk_buf.data() + end, chk);
    return chk_buf;
}

std::vector<uint8_t> TRLMap::CaptureLayoutRecord() {
    std::lock_guard<std::mutex> writer(widen_mutex_);
    return EncodeLayoutLogRecord(std::max<uint64_t>(1, layout_epoch_), *layout_);
}

void TRLMap::AppendLayoutLogRecord(const Layout* prepared) try {
    const auto fail = [&](int error, const char* site) -> void {
        if (layout_log_error_ == 0) layout_log_error_ = error ? error : EIO;
        FailIoTerminal(layout_log_error_, site, io_retry_owner_);
    };
    if (layout_log_error_) fail(layout_log_error_, "trl-layout-prior-failure");
    if (trlmap_dir_.empty()) fail(EINVAL, "trl-layout-empty-directory");
    if (trlmap_dir_.size() > 4096) fail(ENAMETOOLONG, "trl-layout-path");
    if (layout_epoch_ == UINT64_MAX) fail(EOVERFLOW, "trl-layout-epoch");
    const uint64_t epoch = layout_epoch_ + 1;
    const auto record = EncodeLayoutLogRecord(epoch, prepared ? *prepared : *layout_);
    if (record.empty()) fail(EILSEQ, "trl-layout-empty-record");
    std::error_code ec;
    storage::fs::create_directories(trlmap_dir_, ec);
    if (ec) fail(ec.value(), "trl-layout-directory");
    const std::string path = trlmap_dir_ + "/trlmap_layout.log";
    int fd = storage::open(path.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
    if (fd < 0) fail(errno, "trl-layout-append-open");
    detail::StorageFdGuard file(fd);
    size_t done = 0;
    while (done != record.size()) {
        const ssize_t n = storage::write(fd, record.data() + done, record.size() - done);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) fail(n < 0 ? errno : EIO, "trl-layout-append-write");
        done += static_cast<size_t>(n);
    }
    if (storage::fsync(fd) != 0) fail(errno, "trl-layout-append-sync");
    const int written_fd = fd; fd = -1;
    if (storage::close(written_fd) != 0) fail(errno, "trl-layout-append-close");
    fd = storage::open(trlmap_dir_.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) fail(errno, "trl-layout-directory-open");
    if (storage::fsync(fd) != 0) fail(errno, "trl-layout-directory-sync");
    const int directory_fd = fd; fd = -1;
    if (storage::close(directory_fd) != 0) fail(errno, "trl-layout-directory-close");
    layout_epoch_ = epoch;
} catch (const std::bad_alloc&) {
    if (layout_log_error_ == 0) layout_log_error_ = ENOMEM;
    FailIoTerminal(layout_log_error_, "trl-layout-record-allocation", io_retry_owner_);
}

std::vector<TRLMap::LevelLayout> TRLMap::GetLevelLayout() const {
    std::vector<LevelLayout> out;
    RcuReadGuard rcu;
    const Layout* lay = rcu_dereference(layout_);
    const auto& levels = lay->levels;
    out.reserve(levels.size());
    uint64_t logical_base = 0;
    for (uint32_t i = 0; i < static_cast<uint32_t>(levels.size()); i++) {
        const LevelState& level =
            MigrationForLevel(*lay, i) != nullptr && MigrationForLevel(*lay, i)->lazy_regeneration_widen &&
                    MigrationForLevel(*lay, i)->modified_level == i
                ? MigrationForLevel(*lay, i)->staging_levels[i] : levels[i];
        LevelLayout ll;
        ll.levelIdx = i;
        ll.cfg = level.cfg;
        ll.cfg.read_suppressed_values = ValueReadSuppressionMask(level.cfg);
        ll.baseSlot = logical_base;
        ll.slotCount = level.slotCount;
        ll.baseChunk = logical_base / kTrlSlotsPerChunk;
        ll.chunkCount = level.chunkCount;
        ll.bitsPerEntry = level.bitsPerEntry;
        if (!level.value_widths.empty()) {
            auto mm = std::minmax_element(level.value_widths.begin(),
                                          level.value_widths.end());
            ll.minValueWidth = *mm.first;
            ll.maxValueWidth = *mm.second;
        }
        logical_base += level.slotCount;
        out.push_back(ll);
    }
    return out;
}

uint64_t TRLMap::GetPersistenceSequence() const {
    return persistence_sequence_.load(std::memory_order_acquire);
}

void TRLMap::SetPersistenceSequence(uint64_t seq) {
    persistence_sequence_.store(seq, std::memory_order_release);
}

void TRLMap::IncrementPersistenceSequence() {
    persistence_sequence_.fetch_add(1, std::memory_order_release);
}

void TRLMap::AcquireWriterSlot() {
    std::unique_lock<std::mutex> lock(persistence_sem_mutex_);
    persistence_sem_cv_.wait(lock, [this] { return persistence_sem_count_ > 0; });
    --persistence_sem_count_;
}

void TRLMap::ReleaseWriterSlot() {
    std::lock_guard<std::mutex> lock(persistence_sem_mutex_);
    ++persistence_sem_count_;
    persistence_sem_cv_.notify_one();
}

void TRLMap::AcquireAllWriterSlots() {
    for (size_t i = 0; i < persistence_writer_count_; ++i) {
        AcquireWriterSlot();
    }
}

void TRLMap::ReleaseAllWriterSlots() {
    for (size_t i = 0; i < persistence_writer_count_; ++i) {
        ReleaseWriterSlot();
    }
}

// Helper to pack bits into a byte array at a bit offset (used by AppendL0LogEntry and below)
static inline void PackBits(uint8_t* data, size_t bitOffset, uint64_t value, uint32_t numBits) {
    assert(numBits <= 64);
    detail::StorePackedRouteBits(data, bitOffset, value, numBits);
}

void TRLMap::AppendL0LogEntry(const Layout& lay, uint64_t hash, uint16_t value) {
    // In multi-level mode, L0 log entries are expected to route to level 0.
    if (multi_level_enabled_ && LevelForValue(lay.levels, value) != 0) {
        throw std::invalid_argument("TRLMap: L0 log entry value must route to level 0");
    }
    const uint8_t bitSpacePower = lay.levels.empty() ? 0 : lay.levels[0].cfg.bitSpacePower;
    const uint8_t lookaheadBits = lay.levels.empty() ? 0 : lay.levels[0].cfg.lookaheadBits;
    const uint8_t valueBits = lay.levels.empty() ? 0 : lay.levels[0].cfg.valueBits;

    uint32_t num_bits = static_cast<uint32_t>(bitSpacePower) + static_cast<uint32_t>(lookaheadBits);
    if (num_bits == 0) num_bits = 1;
    if (num_bits > 64) num_bits = 64;
    uint32_t vb = static_cast<uint32_t>(valueBits);
    if (vb == 0) vb = 1;
    if (vb > 64) vb = 64;
    const size_t payload_bits = num_bits + vb;
    const size_t entry_size = 1 + (payload_bits + 7) / 8;
    bool should_flush = false;
    {
        std::lock_guard<std::mutex> lock(l0_log_file_mutex_);
        const size_t old_size = l0_log_buffer_.size();
        l0_log_buffer_.resize(old_size + entry_size);
        uint8_t* p = l0_log_buffer_.data() + old_size;
        p[0] = static_cast<uint8_t>(num_bits - 1);
        const uint64_t masked_hash = (num_bits >= 64) ? hash : (hash >> (64 - num_bits));
        const uint64_t masked_value = value & ((1ULL << vb) - 1);
        PackBits(p, 8, masked_hash, num_bits);
        PackBits(p, 8 + num_bits, masked_value, vb);
        should_flush = (++l0_entries_since_flush_ >= 1000);
    }
    if (should_flush) {
        int fd = EnsureL0LogFile();
        if (fd >= 0) {
            FlushL0LogBuffer(fd, false);
        }
        l0_entries_since_flush_ = 0;
    }
}

bool TRLMap::FlushL0LogBuffer(int fd, bool acquireSlot) {
    if (acquireSlot) {
        AcquireWriterSlot();
    }
    std::vector<uint8_t> buf;
    {
        std::lock_guard<std::mutex> lock(l0_log_file_mutex_);
        buf.swap(l0_log_buffer_);
    }
    bool ok = true;
    const uint8_t* p = buf.data();
    size_t remaining = buf.size();
    while (remaining > 0) {
        ssize_t n = axiom::storage::write(fd, p, remaining);
        if (n <= 0) {
            ok = false;
            break;
        }
        p += static_cast<size_t>(n);
        remaining -= static_cast<size_t>(n);
    }
    if (ok && !buf.empty()) {
        ok = (axiom::storage::fsync(fd) == 0);
    }
    if (acquireSlot) {
        ReleaseWriterSlot();
    }
    return ok;
}

int TRLMap::EnsureL0LogFile() {
    {
        std::lock_guard<std::mutex> lock(l0_log_file_mutex_);
        if (current_l0_log_fd_ >= 0) return current_l0_log_fd_;
        if (trlmap_dir_.empty()) return -1;
        size_t dlen = trlmap_dir_.size();
        if (dlen > 4096) return -1;  // sanity: path too long suggests corruption
        uint64_t seq = GetPersistenceSequence();
        char hex[17];
        std::snprintf(hex, sizeof(hex), "%016" PRIx64, seq);
        char path_buf[4096];
        int plen = std::snprintf(path_buf, sizeof(path_buf), "%s/%s.log",
                                 trlmap_dir_.c_str(), hex);
        if (plen < 0 || static_cast<size_t>(plen) >= sizeof(path_buf)) return -1;
        int fd = axiom::storage::open(path_buf, O_WRONLY | O_CREAT | O_APPEND | O_DSYNC | O_NOATIME, 0644);
        if (fd < 0) return -1;
        current_l0_log_fd_ = fd;
        try {
            current_l0_log_path_.assign(path_buf, static_cast<size_t>(plen));
            {
                std::lock_guard<std::mutex> aflock(active_files_mutex_);
                active_files_.push_back(current_l0_log_path_);
            }
        } catch (const std::length_error&) {
            axiom::storage::close(fd);
            current_l0_log_fd_ = -1;
            return -1;
        }
        return fd;
    }
}

void TRLMap::CloseL0LogFile() {
    if (current_l0_log_fd_ >= 0) {
        axiom::storage::close(current_l0_log_fd_);
        current_l0_log_fd_ = -1;
        current_l0_log_path_.clear();
    }
}

int TRLMap::CreateCheckpointFile() {
    if (trlmap_dir_.empty()) return -1;
    if (trlmap_dir_.size() > 4096) return -1;
    uint64_t seq = GetPersistenceSequence();
    char hex[17];
    std::snprintf(hex, sizeof(hex), "%016" PRIx64, seq);
    char path_buf[4096];
    int plen = std::snprintf(path_buf, sizeof(path_buf), "%s/%s.chk",
                             trlmap_dir_.c_str(), hex);
    if (plen < 0 || static_cast<size_t>(plen) >= sizeof(path_buf)) return -1;
    std::string path(path_buf, static_cast<size_t>(plen));
    int fd = axiom::storage::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_NOATIME | O_DSYNC, 0644);
    if (fd < 0) return -1;
    uint8_t header[CHECKPOINT_HEADER_SIZE];
    WriteUint16LE(header, CHECKPOINT_VERSION);
    WriteUint64LE(header + 2, seq);
    WriteUint64LE(header + 10, seq);
    if (multi_level_enabled_) {
        axiom::storage::close(fd);
        axiom::storage::unlink(path.c_str());
        return -1;
    }
    {
        RcuReadGuard rcu;
        const Layout* lay = rcu_dereference(layout_);
        header[18] = static_cast<uint8_t>(lay->levels.empty() ? 0 : lay->levels[0].cfg.bitSpacePower);
        header[19] = static_cast<uint8_t>(lay->levels.empty() ? 0 : lay->levels[0].cfg.lookaheadBits);
        header[20] = static_cast<uint8_t>(lay->levels.empty() ? 0 : lay->levels[0].cfg.valueBits);
    }
    ssize_t n = axiom::storage::write(fd, header, CHECKPOINT_HEADER_SIZE);
    if (n != static_cast<ssize_t>(CHECKPOINT_HEADER_SIZE)) {
        axiom::storage::close(fd);
        axiom::storage::unlink(path.c_str());
        return -1;
    }
    current_chk_fd_ = fd;
    current_chk_path_ = path;
    {
        std::lock_guard<std::mutex> lock(active_files_mutex_);
        active_files_.push_back(path);
    }
    return fd;
}

void TRLMap::CloseCheckpointFile() {
    if (current_chk_fd_ >= 0) {
        axiom::storage::close(current_chk_fd_);
        current_chk_fd_ = -1;
        current_chk_path_.clear();
    }
}

void TRLMap::RunCheckpoint(uint32_t chunks_per_batch) {
    if (chunks_per_batch == 0) chunks_per_batch = 1;
    if (chunks_per_batch > 256) chunks_per_batch = 256;

    size_t total_chunks = 0;
    for (;;) {
        // One read-side section + snapshot per batch, so a concurrent layout
        // publication is only delayed by one batch, never a full checkpoint.
        RcuReadGuard rcu;
        const Layout* lay = rcu_dereference(layout_);
        total_chunks = lay->num_chunks;
        if (checkpoint_next_chunk_ >= total_chunks ||
            checkpoint_worker_stop_.load(std::memory_order_relaxed)) {
            break;
        }
        uint32_t k = static_cast<uint32_t>(std::min<uint64_t>(total_chunks - checkpoint_next_chunk_, chunks_per_batch));

        for (uint32_t i = 0; i < k; i++) {
            LockLayoutChunk(*lay, checkpoint_next_chunk_ + i);
        }

        AcquireAllWriterSlots();
        int l0_fd = EnsureL0LogFile();
        if (l0_fd >= 0) {
            FlushL0LogBuffer(l0_fd, false);
        }
        CloseL0LogFile();
        l0_entries_since_flush_ = 0;
        IncrementPersistenceSequence();

        if (current_chk_fd_ < 0) {
            insertions_since_checkpoint_.store(0, std::memory_order_relaxed);
            if (CreateCheckpointFile() < 0) {
                ReleaseAllWriterSlots();
                for (uint32_t i = 0; i < k; i++) UnlockLayoutChunk(*lay, checkpoint_next_chunk_ + i);
                return;
            }
        }

        uint64_t batch_seq = GetPersistenceSequence();
        IncrementPersistenceSequence();
        ReleaseAllWriterSlots();

        // Serialize batch: 9-byte prefix + k chunk records.
        size_t batch_size = CHECKPOINT_BATCH_PREFIX_SIZE;
        for (uint32_t i = 0; i < k; i++) {
            batch_size += GetSerializedChunkSizeLocked(*lay, checkpoint_next_chunk_ + i);
        }
        std::vector<uint8_t> batch(batch_size);
        uint8_t* p = batch.data();
        WriteUint64LE(p, batch_seq);
        p[8] = static_cast<uint8_t>(k - 1);
        size_t offset = CHECKPOINT_BATCH_PREFIX_SIZE;
        for (uint32_t i = 0; i < k; i++) {
            offset += SerializeChunkLocked(*lay, checkpoint_next_chunk_ + i, batch.data() + offset, batch_size - offset);
            UnlockLayoutChunk(*lay, checkpoint_next_chunk_ + i);
        }

        // Write batch to checkpoint file.
        const uint8_t* wp = batch.data();
        size_t remaining = offset;
        while (remaining > 0) {
            ssize_t n = axiom::storage::write(current_chk_fd_, wp, remaining);
            if (n <= 0) break;
            wp += static_cast<size_t>(n);
            remaining -= static_cast<size_t>(n);
        }

        // Update last_checkpoint_id in header (offset 10, 8 bytes).
        uint8_t seq_buf[8];
        WriteUint64LE(seq_buf, batch_seq);
        ssize_t pw = axiom::storage::pwrite(current_chk_fd_, seq_buf, 8, CHECKPOINT_LAST_ID_OFFSET);
        (void)pw;

        checkpoint_next_chunk_ += k;
    }

    axiom::storage::fsync(current_chk_fd_);
    uint64_t chk_seq = ParseTrlmapFileNumber(current_chk_path_);
    CloseCheckpointFile();
    bool checkpoint_complete = (checkpoint_next_chunk_ >= total_chunks);
    checkpoint_next_chunk_ = 0;

    // Retention: only delete when we completed a full checkpoint.
    // If we exited early (stop), the checkpoint is partial; log files
    // may contain data for unchunked regions - do not delete them.
    if (checkpoint_complete) {
        std::lock_guard<std::mutex> lock(active_files_mutex_);
        while (!active_files_.empty() && ParseTrlmapFileNumber(active_files_.front()) < chk_seq) {
            std::error_code ec;
            axiom::storage::fs::remove(active_files_.front(), ec);
            active_files_.erase(active_files_.begin());
        }
    }
}

void TRLMap::StartCheckpointWorker() {
    checkpoint_worker_stop_.store(false, std::memory_order_relaxed);
    checkpoint_worker_ = std::thread([this]() {
        DiagnosticScope diagnostic_scope(diagnostics_.context());
        // Named for per-class scheduler attribution: 5 unnamed threads were measured
        // burning 1.2-1.46 cores in windows with no merge running -- as much CPU as the
        // entire write path -- and "axiom-cpp" (the process name) could not tell them
        // apart. See project_axiom_reader_runqueue: reader runqueue wait is set by total
        // CPU volume, so any core spent here is a core readers queue behind.
        pthread_setname_np(pthread_self(), "axiom-ckpt");
        NameCurrentThreadStack();
        uint64_t threshold;
        {
            RcuReadGuard rcu;
            threshold = rcu_dereference(layout_)->bit_space_size / 10;
        }
        while (!checkpoint_worker_stop_.load(std::memory_order_relaxed)) {
            if (insertions_since_checkpoint_.load(std::memory_order_relaxed) >= threshold) {
                RunCheckpoint(8);
            }
            std::this_thread::sleep_for(std::chrono::microseconds(10));
        }
    });
}

void TRLMap::StopCheckpointWorker() {
    checkpoint_worker_stop_.store(true, std::memory_order_relaxed);
    if (checkpoint_worker_.joinable()) {
        checkpoint_worker_.join();
    }
}

static inline uint64_t UnpackBits(const uint8_t* data, size_t bitOffset, uint32_t numBits) {
    assert(numBits <= 64);
    return detail::LoadPackedRouteBits(data, bitOffset, numBits);
}

bool TRLMap::ReplayLegacyCheckpointLog(
    const std::vector<std::string>& chk_paths,
    const std::vector<std::string>& log_paths) {
    // Compatibility path for the standalone single-level persistence API.
    // Production Database recovery never enters here: it has live bucket
    // markers and per-SST .trl witnesses.  Keeping the formats disjoint is
    // important because a numeric scratch log must not gain authority over a
    // marker-backed database.
    {
        std::lock_guard<std::mutex> lock(active_files_mutex_);
        active_files_.clear();
        active_files_.insert(active_files_.end(), chk_paths.begin(), chk_paths.end());
        active_files_.insert(active_files_.end(), log_paths.begin(), log_paths.end());
        std::sort(active_files_.begin(), active_files_.end(),
                  [](const std::string& a, const std::string& b) {
                      return ParseTrlmapFileNumber(a) < ParseTrlmapFileNumber(b);
                  });
    }

    bool ok = true;
    auto read_exact = [&](int fd, void* dst, size_t bytes) {
        uint8_t* p = static_cast<uint8_t*>(dst);
        while (bytes != 0) {
            const ssize_t n = axiom::storage::read(fd, p, bytes);
            if (n > 0) {
                p += static_cast<size_t>(n);
                bytes -= static_cast<size_t>(n);
                continue;
            }
            if (n < 0 && errno == EINTR) continue;
            return false;
        }
        return true;
    };

    int chk_fd = -1;
    struct ReplayCheckpointFd {
        int& fd;
        ~ReplayCheckpointFd() { if (fd >= 0) axiom::storage::close(fd); }
    } checkpoint_fd_owner{chk_fd};
    uint64_t chk_batch_seq = UINT64_MAX;
    uint32_t chk_batch_k = 0;
    std::vector<uint8_t> chk_batch_data;
    uint64_t chk_last_chunk_idx = 0;
    auto chk_load_next_batch = [&]() {
        if (chk_fd < 0) {
            chk_batch_seq = UINT64_MAX;
            return false;
        }
        uint8_t prefix[CHECKPOINT_BATCH_PREFIX_SIZE];
        ssize_t first;
        do {
            first = axiom::storage::read(chk_fd, prefix, sizeof(prefix));
        } while (first < 0 && errno == EINTR);
        if (first == 0) {
            chk_batch_seq = UINT64_MAX;
            return false;
        }
        if (first < 0 ||
            (static_cast<size_t>(first) < sizeof(prefix) &&
             !read_exact(chk_fd, prefix + first, sizeof(prefix) - first))) {
            ok = false;
            chk_batch_seq = UINT64_MAX;
            return false;
        }
        chk_batch_seq = ReadUint64LE(prefix);
        chk_batch_k = static_cast<uint32_t>(prefix[8]) + 1;
        chk_batch_data.clear();
        for (uint32_t i = 0; i < chk_batch_k; ++i) {
            uint8_t hdr[TRLMAP_CHUNK_HEADER_SIZE];
            if (!read_exact(chk_fd, hdr, sizeof(hdr))) {
                ok = false;
                chk_batch_seq = UINT64_MAX;
                return false;
            }
            const uint32_t bpe = hdr[8];
            const uint32_t entries = ReadUint32LE(hdr + 9);
            const size_t payload = CalculateAllocationSize(entries, bpe);
            const size_t chunk_size = TRLMAP_CHUNK_HEADER_SIZE +
                                      kTrlChunkBitmapBytes + payload;
            const size_t previous = chk_batch_data.size();
            chk_batch_data.resize(previous + chunk_size);
            std::memcpy(chk_batch_data.data() + previous, hdr, sizeof(hdr));
            if (!read_exact(chk_fd,
                            chk_batch_data.data() + previous + sizeof(hdr),
                            chunk_size - sizeof(hdr))) {
                ok = false;
                chk_batch_seq = UINT64_MAX;
                return false;
            }
            chk_last_chunk_idx = std::max(
                chk_last_chunk_idx, ReadUint64LE(hdr) + 1);
        }
        return true;
    };

    if (!chk_paths.empty()) {
        chk_fd = axiom::storage::open(chk_paths.back().c_str(), O_RDONLY | O_CLOEXEC);
        uint8_t header[CHECKPOINT_HEADER_SIZE];
        if (chk_fd < 0 || !read_exact(chk_fd, header, sizeof(header)) ||
            ReadUint16LE(header) != CHECKPOINT_VERSION) {
            ok = false;
        } else {
            RcuReadGuard rcu;
            const Layout& lay = *rcu_dereference(layout_);
            if (lay.levels.size() != 1 ||
                header[18] != lay.levels[0].cfg.bitSpacePower ||
                header[19] != lay.levels[0].cfg.lookaheadBits ||
                header[20] != lay.levels[0].cfg.valueBits) {
                LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
                    log << "[trl-replay-legacy] checkpoint layout mismatch"
                              << std::endl;
                });
                ok = false;
            } else {
                chk_load_next_batch();
            }
        }
    }

    size_t log_index = 0;
    uint64_t log_seq = UINT64_MAX;
    std::vector<uint8_t> log_data;
    auto log_load_next = [&]() {
        if (log_index >= log_paths.size()) {
            log_seq = UINT64_MAX;
            log_data.clear();
            return;
        }
        const std::string& path = log_paths[log_index++];
        log_seq = ParseTrlmapFileNumber(path);
        axiom::storage::ifstream in(path, std::ios::binary);
        if (!in) {
            ok = false;
            log_seq = UINT64_MAX;
            return;
        }
        log_data.assign(std::istreambuf_iterator<char>(in),
                        std::istreambuf_iterator<char>());
        // Exhausting an istreambuf_iterator does not require setting eofbit;
        // badbit is the actual I/O-failure signal for this read pattern.
        if (in.bad()) ok = false;
    };
    log_load_next();

    uint64_t max_seq = 0;
    while (chk_batch_seq != UINT64_MAX || log_seq != UINT64_MAX) {
        if (chk_batch_seq <= log_seq) {
            size_t offset = 0;
            for (uint32_t i = 0; i < chk_batch_k; ++i) {
                if (offset + TRLMAP_CHUNK_HEADER_SIZE > chk_batch_data.size()) {
                    ok = false;
                    break;
                }
                const uint8_t* record = chk_batch_data.data() + offset;
                const uint64_t chunk = ReadUint64LE(record);
                const uint32_t bpe = record[8];
                const uint32_t entries = ReadUint32LE(record + 9);
                const size_t chunk_size = TRLMAP_CHUNK_HEADER_SIZE +
                    kTrlChunkBitmapBytes + CalculateAllocationSize(entries, bpe);
                if (offset + chunk_size > chk_batch_data.size() ||
                    !DeserializeChunk(chunk, record, chunk_size)) {
                    ok = false;
                    break;
                }
                offset += chunk_size;
            }
            max_seq = std::max(max_seq, chk_batch_seq);
            chk_load_next_batch();
        } else {
            uint32_t value_bits = 1;
            {
                RcuReadGuard rcu;
                const Layout& lay = *rcu_dereference(layout_);
                if (!lay.levels.empty())
                    value_bits = std::max<uint32_t>(1, lay.levels[0].cfg.valueBits);
            }
            size_t offset = 0;
            while (offset < log_data.size()) {
                const uint32_t known_bits =
                    static_cast<uint32_t>(log_data[offset]) + 1;
                if (known_bits > 64) {
                    ok = false;
                    break;
                }
                const size_t record_bytes =
                    1 + (known_bits + value_bits + 7) / 8;
                if (offset + record_bytes > log_data.size()) {
                    ok = false;
                    break;
                }
                const size_t bit_start = offset * 8;
                uint64_t hash = UnpackBits(
                    log_data.data(), bit_start + 8, known_bits);
                if (known_bits < 64) hash <<= (64 - known_bits);
                const uint16_t value = static_cast<uint16_t>(UnpackBits(
                    log_data.data(), bit_start + 8 + known_bits, value_bits));
                ObserveDistinctHashPrefix(hash, known_bits);
                if (value < kTrlMaxValueId)
                    value_entries_[value].fetch_add(1, std::memory_order_relaxed);
                InsertFromHash(hash, value, /*appendToLog=*/false);
                offset += record_bytes;
            }
            max_seq = std::max(max_seq, log_seq);
            log_load_next();
        }
    }
    if (chk_fd >= 0) axiom::storage::close(std::exchange(chk_fd, -1));

    uint64_t total_chunks = 0;
    {
        RcuReadGuard rcu;
        total_chunks = rcu_dereference(layout_)->num_chunks;
    }
    if (ok && !chk_paths.empty() && chk_last_chunk_idx < total_chunks) {
        current_chk_fd_ = axiom::storage::open(chk_paths.back().c_str(),
                                 O_WRONLY | O_APPEND | O_NOATIME);
        if (current_chk_fd_ >= 0) {
            current_chk_path_ = chk_paths.back();
            checkpoint_next_chunk_ = chk_last_chunk_idx;
        }
    }
    if (max_seq != 0) SetPersistenceSequence(max_seq);

    LogDiagnostic(axiom::LogLevel::Info, "routing", [&](std::ostream& log) {
        log << "[trl-replay-legacy] checkpoints=" << chk_paths.size()
                  << " logs=" << log_paths.size()
                  << " status=" << (ok ? "complete" : "incomplete") << std::endl;
    });
    if (ok && enable_checkpoint_worker_) StartCheckpointWorker();
    return ok;
}

bool TRLMap::Replay() {
    if (trlmap_dir_.empty()) return false;
    // Complete a committed selected-value replacement before discovering any
    // witnesses. Replaying both generations as independent owners is invalid.
    if (const auto error = RecoverRunGenerations(trlmap_dir_)) {
        throw std::system_error(error, "recover run generations before route replay");
    }

    bool ok = true;
    size_t replayed_files = 0;
    uint64_t replayed_hashes = 0;
    size_t skipped_uncommitted_files = 0;
    size_t skipped_retired_files = 0;
    size_t reclaimed_scratch_files = 0;
    uint64_t reclaimed_scratch_bytes = 0;
    size_t reclaimed_orphan_files = 0;
    uint64_t reclaimed_orphan_bytes = 0;
    std::unordered_set<uint16_t> live_buckets;
    std::unordered_map<uint16_t, uint64_t> live_bucket_max_seq;
    std::unordered_map<uint16_t, uint64_t> marker_file_numbers;
    std::vector<std::string> trl_paths;
    std::vector<std::string> sst_paths;
    std::vector<std::string> legacy_chk_paths;
    std::vector<std::string> legacy_log_paths;
    {
        std::error_code ec;
        axiom::storage::fs::create_directories(trlmap_dir_, ec);
        if (ec) {
            LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
                log << "[trl-replay] cannot access " << trlmap_dir_ << ": "
                          << ec.message() << std::endl;
            });
            return false;
        }
        for (const auto& entry : axiom::storage::fs::directory_iterator(trlmap_dir_, ec)) {
            if (ec) {
                LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
                    log << "[trl-replay] directory iteration failed: "
                              << ec.message() << std::endl;
                });
                ok = false;
                break;
            }
            if (!entry.is_regular_file(ec)) {
                if (ec) ok = false;
                continue;
            }
            try {
                const std::string name = entry.path().filename().string();
                if (name.size() > 4096) {
                    LogDiagnostic(axiom::LogLevel::Info, "routing", [&](std::ostream& log) {
                        log << "[trl-replay] overlong directory entry" << std::endl;
                    });
                    ok = false;
                    continue;
                }
                // Exact route retirement spills merge-local provenance and
                // hash-domain streams.  They are deliberately NOT a recovery
                // journal: marker+run metadata name the durable physical fragments,
                // and their .trl witnesses rebuild the routing map before a
                // restarted compaction re-witnesses provenance from the SSTs.
                // A crash can therefore leave these files at dataset scale,
                // but can never make them useful on the next Open.  Reclaim
                // them before replay so repeated crashes cannot accumulate
                // unbounded disk debt.  The same applies to the fixed-name
                // atomic metadata temporaries: an unrenamed .tmp was never
                // published.
                const auto has_suffix = [&name](const char* suffix) {
                    const size_t n = std::strlen(suffix);
                    return name.size() >= n &&
                           name.compare(name.size() - n, n, suffix) == 0;
                };
                const bool domain_scratch =
                    name.find("-transfer-domain-") != std::string::npos &&
                    (has_suffix(".out") || has_suffix(".src") ||
                     has_suffix(".xfer"));
                const bool bottom_epoch_scratch =
                    name.find("-bottom-epoch-") != std::string::npos &&
                    (has_suffix(".hash") || has_suffix(".mask") ||
                     has_suffix(".route"));
                const bool bucket_scratch = name.rfind("bucket-", 0) == 0 &&
                    (has_suffix(".provenance") || domain_scratch ||
                     bottom_epoch_scratch ||
                     has_suffix(".tmp"));
                if (bucket_scratch) {
                    std::error_code size_ec;
                    const uint64_t bytes = entry.file_size(size_ec);
                    std::error_code remove_ec;
                    const bool removed = axiom::storage::fs::remove(
                        entry.path(), remove_ec);
                    if (remove_ec) {
                        LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
                            log << "[trl-replay] cannot reclaim scratch "
                                      << entry.path() << ": "
                                      << remove_ec.message() << std::endl;
                        });
                    } else if (removed) {
                        ++reclaimed_scratch_files;
                        if (!size_ec) reclaimed_scratch_bytes += bytes;
                    }
                    continue;
                }
                const std::string extension = entry.path().extension().string();
                const std::string stem = entry.path().stem().string();
                const bool numeric_legacy_stem = stem.size() == 16 &&
                    std::all_of(stem.begin(), stem.end(), [](unsigned char c) {
                        return std::isxdigit(c) != 0;
                    });
                if (extension == ".marker" &&
                    name.rfind("bucket-", 0) == 0) {
                    const auto marker = ParseRunMarker(name);
                    if (!marker || marker->bucket > UINT16_MAX ||
                        marker->file_number == UINT64_MAX) {
                        LogDiagnostic(axiom::LogLevel::Info, "routing", [&](std::ostream& log) {
                            log << "[trl-replay] malformed marker name: " << name << std::endl;
                        });
                        ok = false;
                        continue;
                    }
                    const uint16_t bucket = static_cast<uint16_t>(marker->bucket);
                    const uint64_t max_seq = marker->max_seq;
                    if (!marker_file_numbers.emplace(bucket, marker->file_number).second) {
                        LogDiagnostic(axiom::LogLevel::Info, "routing", [&](std::ostream& log) {
                            log << "[trl-replay] duplicate marker for bucket " << bucket << std::endl;
                        });
                        ok = false;
                        continue;
                    }
                    const std::filesystem::path vpmeta =
                        std::filesystem::path(trlmap_dir_) /
                        ("bucket-" + std::to_string(bucket) + ".vpmeta");
                    const std::filesystem::path runmeta =
                        std::filesystem::path(trlmap_dir_) /
                        ("bucket-" + std::to_string(bucket) + ".rmeta");
                    const std::filesystem::path manifest =
                        std::filesystem::path(trlmap_dir_) /
                        ("bucket-" + std::to_string(bucket) + ".rmanifest");
                    std::error_code vp_ec;
                    const bool have_vpmeta =
                        axiom::storage::fs::is_regular_file(vpmeta, vp_ec);
                    if (vp_ec == std::errc::no_such_file_or_directory)
                        vp_ec.clear();
                    if (vp_ec) {
                        LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
                            log << "[trl-replay] cannot inspect metadata for bucket "
                                      << bucket << ": " << vp_ec.message() << std::endl;
                        });
                        ok = false;
                    } else if (have_vpmeta) {
                        live_buckets.insert(bucket);
                        live_bucket_max_seq[bucket] = max_seq;
                    } else {
                        const bool have_runmeta =
                            axiom::storage::fs::is_regular_file(runmeta, vp_ec);
                        if (vp_ec == std::errc::no_such_file_or_directory)
                            vp_ec.clear();
                        if (vp_ec) {
                            LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
                                log << "[trl-replay] cannot inspect run metadata for bucket "
                                          << bucket << ": " << vp_ec.message() << std::endl;
                            });
                            ok = false;
                        } else if (have_runmeta) {
                            live_buckets.insert(bucket);
                            live_bucket_max_seq[bucket] = max_seq;
                        } else {
                            const bool have_manifest =
                                axiom::storage::fs::is_regular_file(
                                    manifest, vp_ec);
                            if (vp_ec == std::errc::no_such_file_or_directory)
                                vp_ec.clear();
                            if (vp_ec) {
                                LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
                                    log << "[trl-replay] cannot inspect fragment manifest for bucket "
                                              << bucket << ": " << vp_ec.message()
                                              << std::endl;
                                });
                                ok = false;
                            } else if (have_manifest) {
                                live_buckets.insert(bucket);
                                live_bucket_max_seq[bucket] = max_seq;
                            }
                        }
                    }
                } else if (extension == ".trl") {
                    trl_paths.push_back(entry.path().string());
                } else if (extension == ".sst") {
                    sst_paths.push_back(entry.path().string());
                } else if (numeric_legacy_stem && extension == ".chk") {
                    legacy_chk_paths.push_back(entry.path().string());
                } else if (numeric_legacy_stem && extension == ".log") {
                    legacy_log_paths.push_back(entry.path().string());
                }
            } catch (const std::length_error&) {
                LogDiagnostic(axiom::LogLevel::Info, "routing", [&](std::ostream& log) {
                    log << "[trl-replay] overlong numeric directory entry" << std::endl;
                });
                ok = false;
            } catch (...) {
                LogDiagnostic(axiom::LogLevel::Info, "routing", [&](std::ostream& log) {
                    log << "[trl-replay] malformed marker directory entry" << std::endl;
                });
                ok = false;
            }
        }
    }
    std::sort(trl_paths.begin(), trl_paths.end());
    auto legacy_by_seq = [](const std::string& a, const std::string& b) {
        return ParseTrlmapFileNumber(a) < ParseTrlmapFileNumber(b);
    };
    std::sort(legacy_chk_paths.begin(), legacy_chk_paths.end(), legacy_by_seq);
    std::sort(legacy_log_paths.begin(), legacy_log_paths.end(), legacy_by_seq);
    // The database format uses marker+run-metadata+SST+.trl.  The standalone
    // single-level checkpoint API predates it and has no run markers at all.
    // Select that decoder only when the directory is unambiguously legacy;
    // numeric .log leftovers can never override an authoritative DB replay.
    if (trl_paths.empty() && live_buckets.empty() &&
        (!legacy_chk_paths.empty() || !legacy_log_paths.empty())) {
        return ReplayLegacyCheckpointLog(legacy_chk_paths, legacy_log_paths);
    }

    // Run metadata is also the authoritative list of physical fragments inside a
    // live marker. A crash between its atomic source-prefix commit and the
    // following unlink can leave obsolete SST/.trl names in the directory;
    // replaying those witnesses would resurrect intentionally retired routes.
    struct LiveSstables {
        uint64_t file_number = 0;
        std::unordered_set<uint64_t> ids;
    };
    std::unordered_map<uint16_t, LiveSstables> live_sstables;
    std::unordered_map<uint16_t, uint16_t> physical_route_values;
    for (uint16_t bucket : live_buckets) {
        BucketMetadata md;
        const std::string id = "bucket-" + std::to_string(bucket);
        std::error_code mec = md.load_from_disk(trlmap_dir_, id);
        if (mec) {
            LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
                log << "[trl-replay] cannot load authoritative metadata for "
                          << id << ": " << mec.message() << std::endl;
            });
            ok = false;
            continue;
        }
        if (md.file_number != marker_file_numbers.at(bucket)) {
            LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
                log << "[trl-replay] marker/metadata file number mismatch for " << id << std::endl;
            });
            ok = false;
            continue;
        }
        auto& files = live_sstables[bucket];
        files.file_number = md.file_number;
        files.ids.insert(md.sstable_ids.begin(), md.sstable_ids.end());
        std::optional<RunGeneration> generation;
        if (const auto error = LoadRunGeneration(trlmap_dir_, bucket, generation))
            throw std::system_error(error, "load run routing identity");
        if (generation) physical_route_values.emplace(bucket, generation->route_value);
    }

    // A progressive fragment commit publishes one atomic fragment image while
    // other merge lanes may still have open files under the same destination
    // bucket name. After a crash those files are neither inputs nor members of
    // the committed output image. Marker membership alone is therefore too
    // coarse: the reconstructed metadata's exact SST ID set is the physical
    // authority. Reclaim every
    // parseable file outside it before coverage validation, while failing
    // closed (and preserving files) for a live bucket whose metadata did not load.
    enum class PhysicalState { kCommitted, kOrphan, kUnknown };
    auto physical_state = [&](const std::string& path) {
        uint16_t bucket = 0;
        uint64_t sstable = 0;
        if (!ParseTrlFilenameBucket(path, &bucket) ||
            !ParseTrlFilenameSstable(path, &sstable))
            return PhysicalState::kUnknown;
        const auto live = live_sstables.find(bucket);
        if (live_buckets.find(bucket) != live_buckets.end() &&
            live == live_sstables.end())
            return PhysicalState::kUnknown;
        if (live != live_sstables.end() &&
            ParsePhysicalFileNumber(std::filesystem::path(path).filename().string()).value_or(0) ==
                live->second.file_number &&
            live->second.ids.find(sstable) != live->second.ids.end())
            return PhysicalState::kCommitted;
        return PhysicalState::kOrphan;
    };
    auto reclaim_orphan = [&](const std::filesystem::path& path) {
        std::error_code exists_ec;
        if (!axiom::storage::fs::is_regular_file(path, exists_ec) || exists_ec)
            return;
        std::error_code size_ec;
        const uint64_t bytes = axiom::storage::fs::file_size(path, size_ec);
        std::error_code remove_ec;
        if (axiom::storage::fs::remove(path, remove_ec) && !remove_ec) {
            ++reclaimed_orphan_files;
            if (!size_ec) reclaimed_orphan_bytes += bytes;
        }
    };
    for (const std::string& path : sst_paths) {
        if (physical_state(path) != PhysicalState::kOrphan) continue;
        reclaim_orphan(path);
        std::filesystem::path sidecar(path);
        sidecar.replace_extension(".trl");
        reclaim_orphan(sidecar);
    }
    std::vector<std::string> committed_trl_paths;
    committed_trl_paths.reserve(trl_paths.size());
    for (const std::string& path : trl_paths) {
        const PhysicalState state = physical_state(path);
        if (state != PhysicalState::kOrphan) {
            committed_trl_paths.push_back(path);
            continue;
        }
        uint16_t bucket = 0;
        (void)ParseTrlFilenameBucket(path, &bucket);
        if (live_buckets.find(bucket) == live_buckets.end())
            ++skipped_uncommitted_files;
        else
            ++skipped_retired_files;
        reclaim_orphan(path);
        std::filesystem::path sst(path);
        sst.replace_extension(".sst");
        reclaim_orphan(sst);
    }
    trl_paths = std::move(committed_trl_paths);

    if (reclaimed_scratch_files != 0 || reclaimed_orphan_files != 0) {
        // A pool keeps unlinked extents until the catalog records retirement.
        // Make that space reusable before returning the recovered database.
        const int directory = storage::open(trlmap_dir_.c_str(), O_RDONLY | O_DIRECTORY);
        if (directory < 0) return false;
        const int synced = storage::fsync(directory);
        const int closed = storage::close(directory);
        if (synced != 0 || closed != 0) {
            LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
                log << "[trl-replay] cannot synchronize recovery cleanup" << std::endl;
            });
            return false;
        }
    }

    constexpr size_t kMaxTrlFileSize = 64 * 1024 * 1024;  // 64MB cap (compressed)

    std::vector<LevelConfig> level_cfgs;
    uint32_t max_k = 0;
    {
        RcuReadGuard rcu;
        const Layout& lay = *rcu_dereference(layout_);
        level_cfgs.reserve(lay.levels.size());
        for (const LevelState& level : lay.levels) {
            level_cfgs.push_back(level.cfg);
            max_k = std::max(max_k,
                             static_cast<uint32_t>(level.cfg.bitSpacePower) +
                                 static_cast<uint32_t>(level.cfg.lookaheadBits));
        }
    }

    auto route_value_for_physical_bucket = [&](uint16_t bucket,
                                                uint16_t* route_value) {
        const auto binding = physical_route_values.find(bucket);
        if (binding != physical_route_values.end()) {
            for (const LevelConfig& cfg : level_cfgs) {
                // A stable bottom stores its single routing identity with
                // zero value bits. The durable binding is valid there too;
                // physical alternates and empty replacements still name it.
                if (binding->second >= cfg.valueMin && binding->second <= cfg.valueMax) {
                    *route_value = binding->second;
                    return true;
                }
            }
            return false;
        }
        for (const LevelConfig& cfg : level_cfgs) {
            if (bucket >= cfg.valueMin && bucket <= cfg.valueMax) {
                *route_value = bucket;
                return true;
            }
        }
        // The growing bottom has one stable value-less routing identity and
        // two alternating physical file ids.  A sidecar is named after the
        // physical SST, but both physical generations replay into that stable
        // route value.
        for (const LevelConfig& bottom : level_cfgs) {
            if (bottom.valueBits == 0 && bottom.valueMin == bottom.valueMax &&
                bottom.valueMin != std::numeric_limits<uint16_t>::max() &&
                bucket >= static_cast<uint16_t>(bottom.valueMin + 1) &&
                bucket <= static_cast<uint16_t>(bottom.valueMin + 2)) {
                *route_value = bottom.valueMin;
                return true;
            }
        }
        return false;
    };

    struct ReplayFile {
        std::string path;
        uint16_t route_value = 0;
        uint64_t max_seq = 0;
        uint64_t compressed_bytes = 0;
        uint64_t records = 0;
        uint64_t first_record = 0;
        uint32_t min_known_bits = 65;
        uint32_t level_index = 0;
    };
    std::vector<ReplayFile> candidates;
    candidates.reserve(trl_paths.size());
    for (const std::string& path : trl_paths) {
        uint16_t bucket = 0;
        if (!ParseTrlFilenameBucket(path, &bucket)) {
            LogDiagnostic(axiom::LogLevel::Info, "routing", [&](std::ostream& log) {
                log << "[trl-replay] malformed sidecar name: " << path << std::endl;
            });
            ok = false;
            continue;
        }
        // Crash leftovers and not-yet-published compaction outputs do not
        // belong to the recovered map.  Marker files are the live-run commit
        // record, so replay only their sidecars.
        if (live_buckets.find(bucket) == live_buckets.end()) {
            ++skipped_uncommitted_files;
            continue;
        }
        uint64_t sstable = 0;
        auto live_it = live_sstables.find(bucket);
        if (!ParseTrlFilenameSstable(path, &sstable) ||
            live_it == live_sstables.end() ||
            ParsePhysicalFileNumber(std::filesystem::path(path).filename().string()).value_or(0) !=
                live_it->second.file_number ||
            live_it->second.ids.find(sstable) == live_it->second.ids.end()) {
            ++skipped_retired_files;
            continue;
        }
        std::filesystem::path sst_path(path);
        sst_path.replace_extension(".sst");
        std::error_code sst_ec;
        if (!axiom::storage::fs::is_regular_file(sst_path, sst_ec)) {
            // Orphan sidecar from an output that never reached publication.
            // A filesystem error is not an orphan proof, so fail closed.
            if (sst_ec) ok = false;
            continue;
        }

        ReplayFile file;
        file.path = path;
        const auto seq = live_bucket_max_seq.find(bucket);
        if (seq == live_bucket_max_seq.end()) {
            LogDiagnostic(axiom::LogLevel::Info, "routing", [&](std::ostream& log) {
                log << "[trl-replay] live bucket lacks marker recency: "
                          << bucket << std::endl;
            });
            ok = false;
            continue;
        }
        file.max_seq = seq->second;
        if (!route_value_for_physical_bucket(bucket, &file.route_value)) {
            LogDiagnostic(axiom::LogLevel::Info, "routing", [&](std::ostream& log) {
                log << "[trl-replay] live bucket " << bucket
                          << " is outside the persisted routing layout" << std::endl;
            });
            ok = false;
            continue;
        }
        std::error_code ec;
        const auto file_sz = axiom::storage::fs::file_size(path, ec);
        if (ec || file_sz == 0 || file_sz > kMaxTrlFileSize) {
            LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
                log << "[trl-replay] invalid sidecar size: " << path << std::endl;
            });
            ok = false;
            continue;
        }
        file.compressed_bytes = static_cast<uint64_t>(file_sz);
        candidates.push_back(std::move(file));
    }

    const bool derive_replay_geometry = replay_target_fpr_ > 0.0;
    const uint32_t minimum_replay_bits = derive_replay_geometry
        ? static_cast<uint32_t>(kTrlSlotsPerChunkLog2) : max_k;
    detail::ReplayWorkers workers;
    detail::ReplayBatchWorkspace workspace(workers);

    // Pass 1 observes the durable hash prefixes and per-value populations
    // without allocating a single route.  K is a function of the recovered
    // DISTINCT population, so deriving it after insertion necessarily creates
    // the entire map at the seed K first.  At restart that produced a real
    // K=32 bottom beside a K=29 upper level and inflated segpeak by ~45%.
    // Read the bounded witnesses twice to avoid an all-route migration.
    // Streaming preserves the existing memory ceiling on direct-I/O storage
    // as well as the filesystem; recovery never relies on page-cache warmth.
    std::unordered_map<uint16_t, uint64_t> route_counts;
    std::unordered_map<uint16_t, uint32_t> route_min_known_bits;
    std::vector<ReplayFile> valid_files;
    valid_files.reserve(candidates.size());
    workspace.PrepareValidation(replay_pipeline_bytes_);
    const auto validation_started = std::chrono::steady_clock::now();
    const size_t validation_lanes = workspace.validation_lanes();
    std::vector<std::exception_ptr> validation_errors(candidates.size());
    std::vector<uint64_t> observations(workers.lanes());
    workers.Run([&](size_t lane) {
        if (lane >= validation_lanes) return;
        uint64_t distinct_observations = 0;
        for (size_t index = lane; index < candidates.size(); index += validation_lanes) {
            auto& file = candidates[index];
            uint64_t count = 0;
            uint32_t min_bits = 65;
            try {
                workspace.ReadFileOnLane(lane, file.path, file.compressed_bytes, minimum_replay_bits,
                    [&](uint64_t hash, uint32_t num_bits) {
                        if (num_bits >= kDistinctHllPrecision) {
                            UpdateDistinctHashRegister(hash, num_bits);
                            ++distinct_observations;
                        }
                        ++count;
                        min_bits = std::min(min_bits, num_bits);
                    });
                file.records = count;
                file.min_known_bits = min_bits;
            } catch (...) {
                validation_errors[index] = std::current_exception();
            }
        }
        // No per-record shared counter or adjacent per-lane stores. The map
        // remains unpublished until all independent readers have drained.
        observations[lane] = distinct_observations;
    });
    for (uint64_t count : observations)
        distinct_hll_observations_.fetch_add(count, std::memory_order_relaxed);
    for (size_t index = 0; index < candidates.size(); ++index) {
        auto& file = candidates[index];
        if (validation_errors[index]) {
            LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
                log << "[trl-replay] invalid sidecar: " << file.path;
                try { std::rethrow_exception(validation_errors[index]); }
                catch (const std::exception& error) { log << ": " << error.what(); }
                catch (...) { log << ": unknown validation failure"; }
                log << std::endl;
            });
            ok = false;
            continue;
        }
        replayed_hashes += file.records;
        route_counts[file.route_value] += file.records;
        if (file.records != 0) {
            auto [it, inserted] = route_min_known_bits.emplace(
                file.route_value, file.min_known_bits);
            if (!inserted) it->second = std::min(it->second, file.min_known_bits);
        }
        valid_files.push_back(std::move(file));
    }
    LogDiagnostic(axiom::LogLevel::Info, "routing", [&](std::ostream& log) {
        log << "[trl-replay-validation] files=" << candidates.size()
                  << " validation-lanes=" << validation_lanes
                  << " workspace-ceiling=" << workspace.memory_ceiling()
                  << " seconds=" << std::chrono::duration<double>(
                         std::chrono::steady_clock::now() - validation_started).count() << std::endl;
    });

    // PutHashBatchDirect prepends each replayed witness. Replay durable runs
    // oldest-to-newest so the materialized alias runs remain newest-first.
    // Bucket IDs are recycled and carry no recency information.
    std::sort(valid_files.begin(), valid_files.end(),
              [](const ReplayFile& a, const ReplayFile& b) {
                  if (a.max_seq != b.max_seq) return a.max_seq < b.max_seq;
                  if (a.route_value != b.route_value)
                      return a.route_value < b.route_value;
                  return a.path < b.path;
              });

    uint32_t replay_global_k = 0;
    if (derive_replay_geometry && replayed_hashes != 0) {
        const uint64_t distinct_estimate = GetDistinctHashEstimate();
        const uint64_t query_population = static_cast<uint64_t>(std::ceil(
            static_cast<double>(distinct_estimate) * 1.03));
        replay_global_k = std::max<uint32_t>(
            regeneration_keff_floor_.load(std::memory_order_relaxed),
            static_cast<uint32_t>(std::max<int>(
            static_cast<int>(kTrlSlotsPerChunkLog2) + 1,
            ComputeGlobalContractK(query_population, replay_target_fpr_))));

        std::vector<LevelConfig> recovered_cfgs = level_cfgs;
        for (LevelConfig& cfg : recovered_cfgs) {
            uint64_t n = 0;
            uint32_t min_known = 65;
            for (const auto& [value, count] : route_counts) {
                if (value < cfg.valueMin || value > cfg.valueMax) continue;
                n += count;
                const auto known_it = route_min_known_bits.find(value);
                if (known_it != route_min_known_bits.end())
                    min_known = std::min(min_known, known_it->second);
            }

            // Recover the split the governor would choose for this
            // population at the recovered K.
            int bsp = cfg.bitSpacePower;
            if (n != 0)
                bsp = MemoryOptimalBitSpacePower(n, replay_global_k);
            bsp = std::clamp(
                bsp, static_cast<int>(kTrlSlotsPerChunkLog2),
                static_cast<int>(replay_global_k) - 1);
            // A truncated witness can restore a value with zero lookahead
            // debt, but it cannot address a slot using bits it never stored.
            if (n != 0 && min_known <= 64)
                bsp = std::min(bsp, static_cast<int>(min_known));
            cfg.bitSpacePower = static_cast<uint8_t>(bsp);
            cfg.lookaheadBits = static_cast<uint8_t>(replay_global_k - bsp);
        }
        RebuildFromLevelConfigs(recovered_cfgs);
        level_cfgs = std::move(recovered_cfgs);
        // Reconstruct the per-value known-width ledger before insertion.  If
        // global K has grown beyond an old witness, this records regeneration
        // debt explicitly instead of pretending padded zero suffixes are bits.
        for (const auto& [value, known_bits] : route_min_known_bits)
            NotifyBucketCreatedCapped(value, known_bits,
                                      /*count_replenishment=*/false);

        LogDiagnostic(axiom::LogLevel::Info, "routing", [&](std::ostream& log) {
            log << "[trl-replay] derived-layout distinct=" << distinct_estimate
                      << " query-pop-upper=" << query_population
                      << " unified-k=" << replay_global_k << " levels=[";
            for (size_t i = 0; i < level_cfgs.size(); ++i) {
                if (i) log << " ";
                log << static_cast<unsigned>(level_cfgs[i].bitSpacePower)
                          << "+"
                          << static_cast<unsigned>(level_cfgs[i].lookaheadBits);
            }
            log << "]" << std::endl;
        });
    }

    // Pass 2 fills CPU batches across witness-file boundaries. Only disjoint
    // chunks run concurrently; each batch's completion precedes the next one.
    // Files arrive oldest-first and each batch sorts newest-first within a
    // slot, so prepending the batch preserves recency across both boundaries.
    uint64_t batches = 0;
    uint64_t parallel_files = 0, parallel_records = 0, boundary_files = 0;
    size_t input_lanes = 0;
    double input_seconds = 0, sort_seconds = 0, merge_seconds = 0, trim_seconds = 0;
    struct alignas(64) ReplayStats {
        uint64_t merges = 0, reuses = 0, allocations = 0, grows = 0;
        uint64_t presizes = 0, trims = 0, trimmed_bytes = 0;
    };
    std::vector<ReplayStats> statistics(workers.lanes());
    const auto total = [&](auto member) {
        uint64_t sum = 0;
        for (const auto& lane : statistics) sum += lane.*member;
        return sum;
    };
    if (ok) try {
        if (valid_files.size() > UINT32_MAX)
            throw std::runtime_error("too many routing witness files");
        const Layout& replay_layout = *layout_;
        uint64_t next_record = 0;
        for (auto& file : valid_files) {
            file.first_record = next_record;
            if (file.records > UINT64_MAX - next_record)
                throw std::runtime_error("replay record offsets overflow");
            next_record += file.records;
            uint64_t ignored_slot = 0;
            (void)GlobalSlotForHashAndValueWithLevels(0, file.route_value,
                replay_layout.levels, &file.level_index, &ignored_slot);
        }
        const unsigned file_bits = valid_files.size() <= 1 ? 0 :
            64u - static_cast<unsigned>(__builtin_clzll(valid_files.size() - 1));
        const uint64_t file_mask = file_bits == 0 ? 0 : (uint64_t{1} << file_bits) - 1;
        unsigned precision = 0, suffix_bits = 0;
        uint64_t highest_slot = 0;
        for (const auto& level : replay_layout.levels) {
            precision = std::max(precision,
                unsigned(level.cfg.bitSpacePower) + unsigned(level.cfg.lookaheadBits));
            suffix_bits = std::max(suffix_bits, unsigned(level.cfg.lookaheadBits));
            highest_slot = std::max(highest_slot, level.baseSlot + level.slotCount - 1);
        }
        const unsigned slot_bits = highest_slot == 0 ? 0 :
            64u - static_cast<unsigned>(__builtin_clzll(highest_slot));
        // Materialize the numeric slot once, before sorting. A compact tuple
        // contains (global slot, durable file ordinal, lookahead); each radix
        // pass then needs shifts instead of dependent file/level table probes.
        // If the tuple is too wide, retain the prior compact hash representation
        // whenever it fits, so this optimization never enlarges staging records.
        const bool direct_slots = slot_bits + file_bits + suffix_bits <= 64;
        const bool compact = direct_slots || precision + file_bits <= 64;
        workspace.Prepare(replay_pipeline_bytes_, replayed_hashes, compact);
        std::vector<size_t> average_heap(replay_layout.levels.size());
        for (size_t index = 0; index < replay_layout.levels.size(); ++index) {
            const auto& level = replay_layout.levels[index];
            uint64_t population = 0;
            for (const auto& [value, count] : route_counts)
                if (value >= level.cfg.valueMin && value <= level.cfg.valueMax) population += count;
            const uint64_t chunks = level.slotCount >> kTrlSlotsPerChunkLog2;
            const uint64_t average = population / chunks + (population % chunks != 0);
            // An extreme mean outside the representable chunk population is
            // handled by the existing checked incremental path.
            if (average != 0 && average <= UINT32_MAX / level.bitsPerEntry - 3)
                average_heap[index] = HeapAllocationSize(static_cast<uint32_t>(average), level.bitsPerEntry);
        }
        LogDiagnostic(axiom::LogLevel::Info, "routing", [&](std::ostream& log) {
            log << "[trl-replay-budget] pipeline-loan=" << replay_pipeline_bytes_
                      << " route-allowance=" << (replayed_hashes / 8 + (replayed_hashes % 8 != 0))
                      << " workspace-ceiling=" << workspace.memory_ceiling()
                      << " batch-records=" << workspace.capacity()
                      << " record-bytes=" << workspace.record_bytes()
                      << " record-encoding=" << (direct_slots ? "slot" : compact ? "hash" : "wide")
                      << " workers=" << workers.lanes() << std::endl;
        });
        const auto build = [&](auto* record_type, auto direct_tag) {
        using Record = std::remove_pointer_t<decltype(record_type)>;
        constexpr bool direct = decltype(direct_tag)::value;
        const unsigned slot_shift = file_bits + suffix_bits;
        const uint64_t suffix_mask = suffix_bits == 64 ? UINT64_MAX :
            (uint64_t{1} << suffix_bits) - 1;
        const auto file_for = [&](const Record& record) -> uint32_t {
            if constexpr (direct) return (record >> suffix_bits) & file_mask;
            else if constexpr (std::is_same_v<Record, uint64_t>) return record & file_mask;
            else return record.file;
        };
        const auto hash_for = [](const Record& record) -> uint64_t {
            if constexpr (std::is_same_v<Record, uint64_t>) return record;
            else return record.hash;
        };
        const auto slot_for = [&](const Record& record) {
            if constexpr (direct) return record >> slot_shift;
            else {
            const auto& file = valid_files[file_for(record)];
            const auto& level = replay_layout.levels[file.level_index];
            return level.baseSlot + (hash_for(record) >> (64 - level.cfg.bitSpacePower));
            }
        };
        const auto chunk_for = [&](const Record& record) {
            return TrlSlotChunkIndex(slot_for(record));
        };
        const auto merge_chunk = [&](Record* records, size_t count, size_t lane) {
            const uint64_t chunk_index = chunk_for(records[0]);
            const uint32_t level_index = valid_files[file_for(records[0])].level_index;
            const auto& level = replay_layout.levels[level_index];
            if (EnsureLevelSegment(level, chunk_index) == nullptr) throw std::bad_alloc();
            Chunk& chunk = LevelChunkAt(level, chunk_index);
            if (count > UINT32_MAX - chunk.elementCount)
                throw std::runtime_error("replay chunk population overflow");
            const uint32_t old_count = chunk.elementCount;
            const uint32_t elements = old_count + static_cast<uint32_t>(count);
            const uint32_t bits = level.bitsPerEntry;
            const size_t heap_bytes = HeapAllocationSize(elements, bits);
            const size_t old_capacity = TrlChunkEntriesCapacity(chunk);
            const bool reuse = chunk.entries_handle &&
                heap_bytes <= old_capacity && heap_bytes <= workspace.merge_bytes();
            // Anticipate only the physical routes already counted by pass 1.
            // Use the level's average, grow if necessary, and trim after the
            // final batch. Staging keeps its full established capacity.
            const size_t allocation_bytes = std::max(heap_bytes, average_heap[level_index]);
            struct Allocation {
                TrlEntriesHandle handle;
                ~Allocation() { if (handle) TrlEntriesFree(handle); }
            } allocation{reuse ? TrlEntriesHandle{0} : TrlEntriesAlloc(allocation_bytes)};
            if (!reuse && !allocation.handle) throw std::bad_alloc();
            auto bitmap = chunk.bitmap;
            {
                EntriesPin destination_pin(allocation.handle);
                EntriesPin source_pin(chunk.entries_handle);
                uint8_t* destination = reuse ? workspace.merge_buffer(lane) : destination_pin.ptr;
                const uint8_t* source = source_pin.ptr;
                // Copy only affected packed intervals; every output bit is
                // overwritten. No per-entry expansion or whole-chunk memset.
                uint32_t src_entry = 0, dst_entry = 0, old_slot_cursor = 0;
                const detail::PackedRouteRunCopyLayout copy_layout(bits);
                // Both fresh allocations and the idle radix half are disjoint
                // from the resident payload. Emit bytes once, accumulating
                // partial words in registers instead of rewriting boundaries.
                detail::PackedRouteStreamWriter<> output(destination);
                const auto count_old_runs_before = [&](uint32_t end_slot) {
                    uint32_t runs = 0;
                    while (old_slot_cursor < end_slot) {
                        const uint32_t word_index = old_slot_cursor >> 6;
                        uint64_t word = 0;
                        std::memcpy(&word, &chunk.bitmap[word_index * 8], sizeof(word));
                        word &= ~uint64_t{0} << (old_slot_cursor & 63u);
                        const uint32_t end = std::min(end_slot, (word_index + 1) << 6);
                        if (end & 63u) word &= (uint64_t{1} << (end & 63u)) - 1;
                        runs += static_cast<uint32_t>(__builtin_popcountll(word));
                        old_slot_cursor = end;
                    }
                    return runs;
                };
                const auto copy_old_runs = [&](uint32_t runs) {
                    if (!runs) return;
                    if (copy_layout.supported()) {
                        const auto span = detail::CopyPackedRouteRunsToStream(output,
                            source, size_t{src_entry} * bits,
                            old_count - src_entry, runs, copy_layout);
                        if (span.runends != runs)
                            throw std::runtime_error("replay resident run underrun");
                        src_entry += span.entries;
                        dst_entry += span.entries;
                    } else {
                        uint32_t copied_runs = 0;
                        while (src_entry < old_count && copied_runs < runs) {
                            copied_runs += UnpackBits(source, size_t{src_entry} * bits, 1);
                            for (uint32_t offset = 0; offset < bits; offset += 64) {
                                const uint32_t width = std::min<uint32_t>(64, bits - offset);
                                PackBits(destination, size_t{dst_entry} * bits + offset,
                                    UnpackBits(source, size_t{src_entry} * bits + offset, width), width);
                            }
                            ++src_entry; ++dst_entry;
                        }
                        if (copied_runs != runs)
                            throw std::runtime_error("replay wide resident run underrun");
                    }
                };
                for (size_t first = 0; first < count;) {
                    const uint64_t slot = slot_for(records[first]);
                    const uint32_t bit = static_cast<uint32_t>(TrlSlotBitOffsetInChunk(slot));
                    copy_old_runs(count_old_runs_before(bit));
                    const bool occupied = (chunk.bitmap[bit / 8] >> (bit % 8)) & 1u;
                    size_t end = first + 1;
                    while (end < count && slot_for(records[end]) == slot) ++end;
                    for (size_t i = first; i < end; ++i) {
                        const auto& file = valid_files[file_for(records[i])];
                        const uint64_t runend = !occupied && i + 1 == end;
                        const uint8_t lookahead = level.cfg.lookaheadBits;
                        const uint8_t width = std::min<uint8_t>(lookahead,
                            level.value_widths[file.route_value - level.cfg.valueMin]);
                        const uint64_t full_suffix = [&] {
                            if constexpr (direct) return records[i] & suffix_mask;
                            else return ExtractLookahead(hash_for(records[i]), level.cfg.bitSpacePower,
                                                         lookahead, lookaheadConsumed_);
                        }();
                        const uint64_t suffix = full_suffix >> (lookahead - width);
                        const uint64_t value = file.route_value - level.cfg.valueMin;
                        const size_t offset = size_t{dst_entry++} * bits;
                        if (bits <= 64) {
                            const uint64_t packed = runend | (suffix << 1) |
                                (level.cfg.valueBits == 0 ? 0 : (value << (1 + lookahead)));
                            output.Append(packed, bits);
                        } else {
                            PackBits(destination, offset, runend, 1);
                            PackBits(destination, offset + 1, suffix, lookahead);
                            PackBits(destination, offset + 1 + lookahead, value, level.cfg.valueBits);
                        }
                    }
                    if (occupied) copy_old_runs(1);
                    bitmap[bit / 8] |= static_cast<uint8_t>(1u << (bit % 8));
                    old_slot_cursor = bit + 1;
                    first = end;
                }
                copy_old_runs(count_old_runs_before(kTrlSlotsPerChunk));
                if (src_entry != old_count || dst_entry != elements)
                    throw std::runtime_error("replay route conservation failed");
                if (copy_layout.supported()) output.Finish();
                const size_t used_bits = size_t{elements} * bits;
                const size_t used_bytes = (used_bits + 7) / 8;
                if (used_bits & 7)
                    destination[used_bits >> 3] &= static_cast<uint8_t>((1u << (used_bits & 7)) - 1);
                const size_t read_bytes = CalculateAllocationSize(elements, bits);
                if (read_bytes > used_bytes)
                    std::memset(destination + used_bytes, 0, read_bytes - used_bytes);
                if (reuse) std::memcpy(source_pin.ptr, destination, read_bytes);
            }
            if (!reuse) {
                const auto old_handle = chunk.entries_handle;
                TrlStoreEntriesHandle(chunk, allocation.handle);
                allocation.handle = 0;
                TrlChunkSetEntriesCapacity(chunk, allocation_bytes);
                if (old_handle) { TrlEntriesFree(old_handle); ++statistics[lane].grows; }
                ++statistics[lane].allocations;
                if (allocation_bytes > heap_bytes) ++statistics[lane].presizes;
            }
            TrlStoreElementCount(chunk, elements);
            chunk.bitmap = bitmap;
            if (!ValidateChunkLocked(chunk, bits, "replay-batch", chunk_index, diagnostics_.context()))
                throw std::runtime_error("replay produced an invalid chunk");
            level_packed_entry_counts_[level_index].fetch_add(count, std::memory_order_relaxed);
            return reuse;
        };
        size_t populated = 0;
        size_t batch_first_file = 0;
        uint64_t batch_first_offset = 0;
        const auto apply_batch = [&] {
            if (!populated) return;
            const auto sort_started = std::chrono::steady_clock::now();
            workspace.SortGroupedFiles<Record>(populated, slot_for,
                batch_first_file, batch_first_offset, valid_files.size(),
                [&](size_t file) { return valid_files[file].records; });
            const auto sort_finished = std::chrono::steady_clock::now();
            sort_seconds += std::chrono::duration<double>(sort_finished - sort_started).count();
            auto* records = workspace.Records<Record>();
            const size_t lanes = workers.lanes();
            std::vector<size_t> cuts(lanes + 1);
            cuts[lanes] = populated;
            for (size_t lane = 1; lane < lanes; ++lane) {
                size_t cut = std::max(cuts[lane - 1], populated * lane / lanes);
                while (cut < populated && cut > 0 && chunk_for(records[cut - 1]) == chunk_for(records[cut])) ++cut;
                cuts[lane] = cut;
            }
            workers.Run([&](size_t lane) {
                for (size_t first = cuts[lane]; first < cuts[lane + 1];) {
                    size_t end = first + 1;
                    const uint64_t chunk = chunk_for(records[first]);
                    while (end < cuts[lane + 1] && chunk_for(records[end]) == chunk) ++end;
                    if (merge_chunk(records + first, end - first, lane)) ++statistics[lane].reuses;
                    ++statistics[lane].merges;
                    first = end;
                }
            });
            size_t remaining = populated;
            while (remaining != 0) {
                if (batch_first_file >= valid_files.size())
                    throw std::runtime_error("replay batch file cursor overflow");
                const uint64_t file_records = valid_files[batch_first_file].records;
                const size_t used = static_cast<size_t>(
                    std::min<uint64_t>(remaining, file_records - batch_first_offset));
                remaining -= used;
                batch_first_offset += used;
                if (batch_first_offset == file_records) {
                    ++batch_first_file;
                    batch_first_offset = 0;
                }
            }
            populated = 0;
            ++batches;
            merge_seconds += std::chrono::duration<double>(
                std::chrono::steady_clock::now() - sort_finished).count();
            if (batches % 8 == 0)
                LogDiagnostic(axiom::LogLevel::Info, "routing", [&](std::ostream& log) {
                    log << "[trl-replay-progress] batches=" << batches
                              << " records=" << batches * workspace.capacity()
                              << " total=" << replayed_hashes << std::endl;
                });
        };
        const auto encode = [&](uint64_t hash, size_t index, const auto& level) -> Record {
            if constexpr (direct) {
                const uint64_t slot = level.baseSlot + (hash >> (64 - level.cfg.bitSpacePower));
                const uint64_t suffix = ExtractLookahead(hash, level.cfg.bitSpacePower,
                    level.cfg.lookaheadBits, lookaheadConsumed_);
                return (slot << slot_shift) | (uint64_t{index} << suffix_bits) | suffix;
            } else if constexpr (std::is_same_v<Record, uint64_t>)
                return (hash & ~file_mask) | index;
            else return {hash, static_cast<uint32_t>(index)};
        };
        for (size_t index = 0; index < valid_files.size();) {
            // Whole files fill predetermined, disjoint intervals in durable
            // order. Extra decoders temporarily occupy the idle sort half;
            // every reader drains before sorting or merging may reuse it.
            size_t end = index, count = 0;
            const size_t available = workspace.capacity() - populated;
            while (end < valid_files.size() && valid_files[end].records <= available - count) {
                count += static_cast<size_t>(valid_files[end].records);
                ++end;
            }
            if (end != index) {
                const auto input_started = std::chrono::steady_clock::now();
                auto* output = workspace.Records<Record>() + populated;
                const uint64_t first_record = valid_files[index].first_record;
                std::atomic<size_t> next_file{index};
                input_lanes = std::max(input_lanes, workspace.RunFileReaders([&](size_t lane, size_t) {
                    for (;;) {
                        const size_t file_index = next_file.fetch_add(1, std::memory_order_relaxed);
                        if (file_index >= end) break;
                        const auto& file = valid_files[file_index];
                        const auto& level = replay_layout.levels[file.level_index];
                        auto* destination = output + (file.first_record - first_record);
                        uint64_t observed = 0;
                        workspace.ReadFileOnInputLane(lane, file.path, file.compressed_bytes,
                            minimum_replay_bits, [&](uint64_t hash, uint32_t) {
                                if (observed == file.records)
                                    throw std::runtime_error("routing witness grew during replay");
                                destination[observed++] = encode(hash, file_index, level);
                            });
                        if (observed != file.records)
                            throw std::runtime_error("routing witness changed during replay");
                    }
                }));
                input_seconds += std::chrono::duration<double>(
                    std::chrono::steady_clock::now() - input_started).count();
                parallel_files += end - index;
                parallel_records += count;
                replayed_files += end - index;
                populated += count;
                index = end;
                if (populated == workspace.capacity()) apply_batch();
                continue;
            }
            // Keep a crossing file's decoder outside both radix halves. Its
            // callback can flush an exactly full batch, then resume decoding
            // into the next one. No capacity or file boundary is rounded down.
            const auto& file = valid_files[index];
            const auto& level = replay_layout.levels[file.level_index];
            uint64_t observed = 0;
            auto* output = workspace.Records<Record>();
            const auto input_started = std::chrono::steady_clock::now();
            const double apply_before = sort_seconds + merge_seconds;
            workspace.ReadFile(file.path, file.compressed_bytes, minimum_replay_bits,
                [&](uint64_t hash, uint32_t) {
                    if (observed == file.records)
                        throw std::runtime_error("routing witness grew during replay");
                    output[populated++] = encode(hash, index, level);
                    ++observed;
                    if (populated == workspace.capacity()) {
                        apply_batch();
                        output = workspace.Records<Record>();
                    }
                });
            input_seconds += std::chrono::duration<double>(
                std::chrono::steady_clock::now() - input_started).count() -
                (sort_seconds + merge_seconds - apply_before);
            if (observed != file.records)
                throw std::runtime_error("routing witness changed during replay");
            ++replayed_files;
            ++boundary_files;
            ++index;
        }
        apply_batch();
        };
        if (direct_slots) build(static_cast<uint64_t*>(nullptr), std::true_type{});
        else if (compact) build(static_cast<uint64_t*>(nullptr), std::false_type{});
        else build(static_cast<detail::ReplayBatchRecord*>(nullptr), std::false_type{});
        // Every route is now installed. Drop the temporary average reservation
        // before returning from Open; no excess capacity survives into operation.
        // Each lane owns disjoint chunks and no entry pin spans Rinne realloc.
        const auto trim_started = std::chrono::steady_clock::now();
        workers.Run([&](size_t lane) {
            for (uint64_t index = replay_layout.num_chunks * lane / workers.lanes();
                 index < replay_layout.num_chunks * (lane + 1) / workers.lanes(); ++index) {
                Chunk* chunk = LoadLayoutChunk(replay_layout, index);
                if (!chunk || !chunk->entries_handle) continue;
                const auto& level = replay_layout.levels[LevelForChunkIdx(replay_layout.levels, index)];
                const size_t needed = HeapAllocationSize(chunk->elementCount, level.bitsPerEntry);
                const size_t target = TrlEntriesRequestBlockSize(needed);
                const size_t capacity = TrlChunkEntriesCapacity(*chunk);
                if (capacity <= target) continue;
                const auto handle = TrlEntriesRealloc(chunk->entries_handle, needed);
                if (!handle) throw std::bad_alloc();
                TrlStoreEntriesHandle(*chunk, handle);
                TrlChunkSetEntriesCapacity(*chunk, needed);
                if (TrlChunkEntriesCapacity(*chunk) != target)
                    throw std::runtime_error("replay trim retained excess chunk capacity");
                statistics[lane].trimmed_bytes += capacity - target;
                ++statistics[lane].trims;
            }
        });
        for (const auto& [value, count] : route_counts)
            if (value < kTrlMaxValueId)
                value_entries_[value].fetch_add(count, std::memory_order_relaxed);
        trim_seconds = std::chrono::duration<double>(
            std::chrono::steady_clock::now() - trim_started).count();
    } catch (const std::exception& error) {
        ok = false;
        LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
            log << "[trl-replay] construction failed: " << error.what() << std::endl;
        });
    }
    LogDiagnostic(axiom::LogLevel::Info, "routing", [&](std::ostream& log) {
        log << "[trl-replay-timing] input-seconds=" << input_seconds
                  << " sort-seconds=" << sort_seconds << " merge-seconds=" << merge_seconds
                  << " trim-seconds=" << trim_seconds << std::endl;
    });
    LogDiagnostic(axiom::LogLevel::Info, "routing", [&](std::ostream& log) {
        log << "[trl-replay-input] input-lanes=" << input_lanes
                  << " parallel-files=" << parallel_files << " parallel-records=" << parallel_records
                  << " boundary-files=" << boundary_files << std::endl;
    });
    LogDiagnostic(axiom::LogLevel::Info, "routing", [&](std::ostream& log) {
        log << "[trl-replay-build] chunk-merges="
                  << total(&ReplayStats::merges)
                  << " batches=" << batches << " batch-records=" << workspace.capacity()
                  << " workspace-ceiling=" << workspace.memory_ceiling()
                  << " record-bytes=" << workspace.record_bytes()
                  << " reused-chunks=" << total(&ReplayStats::reuses)
                  << " entry-allocations=" << total(&ReplayStats::allocations)
                  << " grown-chunks=" << total(&ReplayStats::grows)
                  << " presized-chunks=" << total(&ReplayStats::presizes)
                  << " trimmed-chunks=" << total(&ReplayStats::trims)
                  << " trimmed-bytes=" << total(&ReplayStats::trimmed_bytes)
                  << " workers=" << workers.lanes()
                  << " scratch-written=0 scratch-read=0 scratch-peak-logical-bytes=0" << std::endl;
    });
    LogDiagnostic(axiom::LogLevel::Info, "routing", [&](std::ostream& log) {
        log << "[trl-replay] files=" << replayed_files
                  << " hashes=" << replayed_hashes
                  << " skipped-uncommitted=" << skipped_uncommitted_files
                  << " skipped-retired=" << skipped_retired_files
                  << " reclaimed-scratch-files=" << reclaimed_scratch_files
                  << " reclaimed-scratch-bytes=" << reclaimed_scratch_bytes
                  << " reclaimed-orphan-files=" << reclaimed_orphan_files
                  << " reclaimed-orphan-bytes=" << reclaimed_orphan_bytes
                  << " status=" << (ok ? "complete" : "incomplete") << std::endl;
    });

    if (ok && enable_checkpoint_worker_) {
        StartCheckpointWorker();
    }

    return ok;
}

size_t TRLMap::GetSerializedChunkSizeLocked(const Layout& lay, uint64_t chunkIdx) const {
    if (chunkIdx >= lay.num_chunks) return 0;
    const Chunk* chunk = LoadLayoutChunk(lay, chunkIdx);
    if (chunk == nullptr) return 0;  // detached
    uint32_t ec = chunk->elementCount;
    const uint32_t li = LevelForChunkIdx(lay.levels, chunkIdx);
    const uint32_t bitsPerEntry = lay.levels.empty() ? 0 : lay.levels[li].bitsPerEntry;
    size_t entryBytes = CalculateAllocationSize(ec, bitsPerEntry);
    return TRLMAP_CHUNK_HEADER_SIZE + axiom::kTrlChunkBitmapBytes + entryBytes;
}

size_t TRLMap::SerializeChunkLocked(const Layout& lay, uint64_t chunkIdx, uint8_t* out,
                                    size_t outCapacity) {
    if (chunkIdx >= lay.num_chunks || out == nullptr || outCapacity == 0) return 0;
    const Chunk* chunk = LoadLayoutChunk(lay, chunkIdx);
    if (chunk == nullptr) return 0;
    uint32_t ec = chunk->elementCount;
    const uint32_t li = LevelForChunkIdx(lay.levels, chunkIdx);
    const uint32_t bitsPerEntry = lay.levels.empty() ? 0 : lay.levels[li].bitsPerEntry;
    size_t entryBytes = CalculateAllocationSize(ec, bitsPerEntry);
    size_t totalSize = TRLMAP_CHUNK_HEADER_SIZE + axiom::kTrlChunkBitmapBytes + entryBytes;
    if (outCapacity < totalSize) return 0;
    WriteUint64LE(out, chunkIdx);
    out[8] = static_cast<uint8_t>(bitsPerEntry);
    WriteUint32LE(out + 9, ec);
    std::memcpy(out + TRLMAP_CHUNK_HEADER_SIZE, chunk->bitmap.data(), axiom::kTrlChunkBitmapBytes);
    if (entryBytes > 0 && chunk->entries_handle != 0) {
        uint8_t* src = PinEntries(chunk->entries_handle);
        std::memcpy(out + TRLMAP_CHUNK_HEADER_SIZE + axiom::kTrlChunkBitmapBytes, src, entryBytes);
        ReleaseEntries(chunk->entries_handle);
    }
    return totalSize;
}

// Helper: shift bits right (dst > src). Makes room for insert. Copies backward so overlap is safe.
static void ShiftBitsRight(uint8_t* data, size_t srcBitOffset, size_t dstBitOffset, size_t numBits) {
    // Byte-aligned fast path
    if ((srcBitOffset & 7) == 0 && (dstBitOffset & 7) == 0 && (numBits & 7) == 0) {
        size_t srcByte = srcBitOffset / 8;
        size_t dstByte = dstBitOffset / 8;
        size_t numBytes = numBits / 8;
        std::memmove(data + dstByte, data + srcByte, numBytes);
        return;
    }
    size_t srcByteStart = srcBitOffset / 8;
    size_t srcByteEnd = (srcBitOffset + numBits - 1) / 8;
    size_t dstByteStart = dstBitOffset / 8;
    size_t dstByteEnd = (dstBitOffset + numBits - 1) / 8;
    if (numBits < 64 && (srcByteEnd - srcByteStart + 1) < 8) {
        size_t bitsRemaining = numBits;
        size_t currentSrcBit = srcBitOffset + numBits - 1;
        size_t currentDstBit = dstBitOffset + numBits - 1;
        while (bitsRemaining > 0) {
            size_t srcBitInByte = currentSrcBit % 8;
            size_t dstBitInByte = currentDstBit % 8;
            size_t srcBitsAvailable = srcBitInByte + 1;
            size_t dstBitsAvailable = dstBitInByte + 1;
            size_t chunkSize = bitsRemaining;
            if (chunkSize > srcBitsAvailable) chunkSize = srcBitsAvailable;
            if (chunkSize > dstBitsAvailable) chunkSize = dstBitsAvailable;
            for (size_t i = 0; i < chunkSize; i++) {
                size_t srcBit = currentSrcBit - i;
                size_t dstBit = currentDstBit - i;
                size_t srcB = srcBit / 8;
                size_t srcBIdx = srcBit % 8;
                size_t dstB = dstBit / 8;
                size_t dstBIdx = dstBit % 8;
                uint8_t bit = (data[srcB] >> srcBIdx) & 1;
                if (bit) data[dstB] |= (1 << dstBIdx);
                else data[dstB] &= ~(1 << dstBIdx);
            }
            if (currentSrcBit >= chunkSize) currentSrcBit -= chunkSize;
            else break;
            if (currentDstBit >= chunkSize) currentDstBit -= chunkSize;
            else break;
            bitsRemaining -= chunkSize;
        }
        return;
    }
    size_t bitsRemaining = numBits;
    size_t currentSrcByte = srcByteEnd;
    size_t currentDstByte = dstByteEnd;
    size_t currentSrcBit = (srcBitOffset + numBits - 1) % 8;
    size_t currentDstBit = (dstBitOffset + numBits - 1) % 8;
    while (bitsRemaining > 0) {
        size_t chunkBits = bitsRemaining;
        if (chunkBits > 64) chunkBits = 64;
        size_t srcBytesNeeded = ((currentSrcBit + 1 + chunkBits - 1) / 8) + 1;
        if (srcBytesNeeded > (currentSrcByte - srcByteStart + 1)) srcBytesNeeded = currentSrcByte - srcByteStart + 1;
        if (srcBytesNeeded > 8) srcBytesNeeded = 8;
        size_t dstBytesNeeded = ((currentDstBit + 1 + chunkBits - 1) / 8) + 1;
        if (dstBytesNeeded > (currentDstByte - dstByteStart + 1)) dstBytesNeeded = currentDstByte - dstByteStart + 1;
        if (dstBytesNeeded > 8) dstBytesNeeded = 8;
        if (chunkBits > (srcBytesNeeded * 8 - (8 - currentSrcBit - 1))) chunkBits = srcBytesNeeded * 8 - (8 - currentSrcBit - 1);
        if (chunkBits > (dstBytesNeeded * 8 - (8 - currentDstBit - 1))) chunkBits = dstBytesNeeded * 8 - (8 - currentDstBit - 1);
        if (chunkBits > bitsRemaining) chunkBits = bitsRemaining;
        if (chunkBits == 0) break;
        uint64_t srcWord = 0;
        size_t srcLoadByte = currentSrcByte - srcBytesNeeded + 1;
        if (srcLoadByte < srcByteStart) srcLoadByte = srcByteStart;
        size_t dstLoadByte = currentDstByte - dstBytesNeeded + 1;
        if (dstLoadByte < dstByteStart) dstLoadByte = dstByteStart;
        size_t srcEndBitInWord = (currentSrcByte - srcLoadByte) * 8 + currentSrcBit;
        if (chunkBits > srcEndBitInWord + 1) chunkBits = srcEndBitInWord + 1;
        size_t dstEndBitInWord = (currentDstByte - dstLoadByte) * 8 + currentDstBit;
        if (chunkBits > dstEndBitInWord + 1) chunkBits = dstEndBitInWord + 1;
        if (chunkBits == 0) break;
        for (size_t i = 0; i < srcBytesNeeded && (srcLoadByte + i) <= currentSrcByte; i++) {
            if (srcLoadByte + i <= srcByteEnd)
                srcWord |= (static_cast<uint64_t>(data[srcLoadByte + i]) << (i * 8));
        }
        size_t srcBitPosInWord = ((currentSrcByte - srcLoadByte) * 8) + currentSrcBit - chunkBits + 1;
        // chunkBits can legitimately reach 64; (1ULL << 64) is UB (x86 wraps the
        // shift count to 0, yielding an empty mask that silently skips the chunk).
        uint64_t chunkMask = (chunkBits >= 64) ? ~0ULL : ((1ULL << chunkBits) - 1);
        uint64_t srcMask = chunkMask << srcBitPosInWord;
        uint64_t extractedBits = (srcWord & srcMask) >> srcBitPosInWord;
        uint64_t dstWord = 0;
        for (size_t i = 0; i < dstBytesNeeded && (dstLoadByte + i) <= currentDstByte; i++) {
            if (dstLoadByte + i <= dstByteEnd)
                dstWord |= (static_cast<uint64_t>(data[dstLoadByte + i]) << (i * 8));
        }
        size_t dstBitPosInWord = ((currentDstByte - dstLoadByte) * 8) + currentDstBit - chunkBits + 1;
        uint64_t dstClearMask = ~(chunkMask << dstBitPosInWord);
        dstWord = (dstWord & dstClearMask) | (extractedBits << dstBitPosInWord);
        for (size_t i = 0; i < dstBytesNeeded && (dstLoadByte + i) <= currentDstByte; i++) {
            if (dstLoadByte + i <= dstByteEnd)
                data[dstLoadByte + i] = static_cast<uint8_t>((dstWord >> (i * 8)) & 0xFF);
        }
        if (chunkBits <= (currentSrcBit + 1)) {
            if (currentSrcBit >= chunkBits) currentSrcBit -= chunkBits;
            else {
                if (currentSrcByte > srcByteStart) { currentSrcByte--; currentSrcBit = 7; }
                else break;
            }
        } else {
            size_t bitsInCurrentByte = currentSrcBit + 1;
            size_t remainingBits = chunkBits - bitsInCurrentByte;
            if (currentSrcByte >= (remainingBits / 8) + 1) {
                currentSrcByte -= (remainingBits / 8) + 1;
                currentSrcBit = 7 - (remainingBits % 8);
            } else break;
        }
        if (chunkBits <= (currentDstBit + 1)) {
            if (currentDstBit >= chunkBits) currentDstBit -= chunkBits;
            else {
                if (currentDstByte > dstByteStart) { currentDstByte--; currentDstBit = 7; }
                else break;
            }
        } else {
            size_t bitsInCurrentByte = currentDstBit + 1;
            size_t remainingBits = chunkBits - bitsInCurrentByte;
            if (currentDstByte >= (remainingBits / 8) + 1) {
                currentDstByte -= (remainingBits / 8) + 1;
                currentDstBit = 7 - (remainingBits % 8);
            } else break;
        }
        bitsRemaining -= chunkBits;
        if (currentSrcByte < srcByteStart || currentDstByte < dstByteStart) break;
    }
}

// Helper: shift bits left (dst < src). Closes a gap (e.g. after remove). Copies forward so overlap is safe.
// Mirrors ShiftBitsRight structure: byte-aligned fast path, small unaligned path, then 64-bit chunk forward iteration.
static void ShiftBitsLeft(uint8_t* data, size_t srcBitOffset, size_t dstBitOffset, size_t numBits) {
    // Byte-aligned fast path
    if ((srcBitOffset & 7) == 0 && (dstBitOffset & 7) == 0 && (numBits & 7) == 0) {
        size_t srcByte = srcBitOffset / 8;
        size_t dstByte = dstBitOffset / 8;
        size_t numBytes = numBits / 8;
        std::memmove(data + dstByte, data + srcByte, numBytes);
        return;
    }
    size_t srcByteStart = srcBitOffset / 8;
    size_t srcByteEnd = (srcBitOffset + numBits - 1) / 8;
    size_t dstByteStart = dstBitOffset / 8;
    size_t dstByteEnd = (dstBitOffset + numBits - 1) / 8;
    // Small unaligned path: copy forward bit-by-bit in small chunks (mirror of right's backward small path)
    if (numBits < 64 && (srcByteEnd - srcByteStart + 1) < 8) {
        size_t bitsRemaining = numBits;
        size_t currentSrcBit = srcBitOffset;
        size_t currentDstBit = dstBitOffset;
        while (bitsRemaining > 0) {
            size_t srcBitInByte = currentSrcBit % 8;
            size_t dstBitInByte = currentDstBit % 8;
            size_t srcBitsAvailable = 8 - srcBitInByte;
            size_t dstBitsAvailable = 8 - dstBitInByte;
            size_t chunkSize = bitsRemaining;
            if (chunkSize > srcBitsAvailable) chunkSize = srcBitsAvailable;
            if (chunkSize > dstBitsAvailable) chunkSize = dstBitsAvailable;
            for (size_t i = 0; i < chunkSize; i++) {
                size_t srcBit = currentSrcBit + i;
                size_t dstBit = currentDstBit + i;
                size_t srcB = srcBit / 8;
                size_t srcBIdx = srcBit % 8;
                size_t dstB = dstBit / 8;
                size_t dstBIdx = dstBit % 8;
                uint8_t bit = (data[srcB] >> srcBIdx) & 1;
                if (bit) data[dstB] |= (1 << dstBIdx);
                else data[dstB] &= ~(1 << dstBIdx);
            }
            currentSrcBit += chunkSize;
            currentDstBit += chunkSize;
            bitsRemaining -= chunkSize;
        }
        return;
    }
    // Forward 64-bit chunk path: iterate from start of range toward end
    size_t bitsRemaining = numBits;
    size_t currentSrcByte = srcByteStart;
    size_t currentDstByte = dstByteStart;
    size_t currentSrcBit = srcBitOffset % 8;
    size_t currentDstBit = dstBitOffset % 8;
    while (bitsRemaining > 0) {
        size_t chunkBits = bitsRemaining;
        if (chunkBits > 64) chunkBits = 64;
        // Bytes needed to cover chunkBits bits starting at (currentSrcByte, currentSrcBit)
        size_t srcBitsInFirstByte = 8 - currentSrcBit;
        size_t srcBytesNeeded = 1;
        if (chunkBits > srcBitsInFirstByte)
            srcBytesNeeded += (chunkBits - srcBitsInFirstByte + 7) / 8;
        if (currentSrcByte + srcBytesNeeded > srcByteEnd + 1) srcBytesNeeded = srcByteEnd - currentSrcByte + 1;
        if (srcBytesNeeded > 8) srcBytesNeeded = 8;
        size_t dstBitsInFirstByte = 8 - currentDstBit;
        size_t dstBytesNeeded = 1;
        if (chunkBits > dstBitsInFirstByte)
            dstBytesNeeded += (chunkBits - dstBitsInFirstByte + 7) / 8;
        if (currentDstByte + dstBytesNeeded > dstByteEnd + 1) dstBytesNeeded = dstByteEnd - currentDstByte + 1;
        if (dstBytesNeeded > 8) dstBytesNeeded = 8;
        size_t srcBitsAvailable = srcBytesNeeded * 8 - currentSrcBit;
        size_t dstBitsAvailable = dstBytesNeeded * 8 - currentDstBit;
        if (chunkBits > srcBitsAvailable) chunkBits = srcBitsAvailable;
        if (chunkBits > dstBitsAvailable) chunkBits = dstBitsAvailable;
        if (chunkBits > bitsRemaining) chunkBits = bitsRemaining;
        if (chunkBits == 0) break;
        // Load source word (chunk starts at (currentSrcByte, currentSrcBit), length chunkBits)
        uint64_t srcWord = 0;
        for (size_t i = 0; i < srcBytesNeeded && (currentSrcByte + i) <= srcByteEnd; i++)
            srcWord |= (static_cast<uint64_t>(data[currentSrcByte + i]) << (i * 8));
        size_t srcBitPosInWord = currentSrcBit;
        // chunkBits can legitimately reach 64; (1ULL << 64) is UB (x86 wraps the
        // shift count to 0, yielding an empty mask that silently skips the chunk).
        uint64_t chunkMask = (chunkBits >= 64) ? ~0ULL : ((1ULL << chunkBits) - 1);
        uint64_t srcMask = chunkMask << srcBitPosInWord;
        uint64_t extractedBits = (srcWord & srcMask) >> srcBitPosInWord;
        // Load dest word, clear range, OR in extracted bits
        uint64_t dstWord = 0;
        for (size_t i = 0; i < dstBytesNeeded && (currentDstByte + i) <= dstByteEnd; i++)
            dstWord |= (static_cast<uint64_t>(data[currentDstByte + i]) << (i * 8));
        size_t dstBitPosInWord = currentDstBit;
        uint64_t dstClearMask = ~(chunkMask << dstBitPosInWord);
        dstWord = (dstWord & dstClearMask) | (extractedBits << dstBitPosInWord);
        for (size_t i = 0; i < dstBytesNeeded && (currentDstByte + i) <= dstByteEnd; i++)
            data[currentDstByte + i] = static_cast<uint8_t>((dstWord >> (i * 8)) & 0xFF);
        // Advance forward by chunkBits
        currentSrcBit += chunkBits;
        currentSrcByte += currentSrcBit / 8;
        currentSrcBit %= 8;
        currentDstBit += chunkBits;
        currentDstByte += currentDstBit / 8;
        currentDstBit %= 8;
        bitsRemaining -= chunkBits;
        if (currentSrcByte > srcByteEnd || currentDstByte > dstByteEnd) break;
    }
}

// Wrapper: no-op if src == dst; otherwise routes to ShiftBitsRight (dst > src) or ShiftBitsLeft (dst < src).
static void ShiftBits(uint8_t* data, size_t srcBitOffset, size_t dstBitOffset, size_t numBits) {
    if (srcBitOffset == dstBitOffset || numBits == 0) return;
    if (dstBitOffset > srcBitOffset)
        ShiftBitsRight(data, srcBitOffset, dstBitOffset, numBits);
    else
        ShiftBitsLeft(data, srcBitOffset, dstBitOffset, numBits);
}

// Cross-buffer bit-block copy: dst[dstBitOffset, +numBits) <- src[srcBitOffset, +numBits).
// The two buffers MUST NOT overlap (forward-only, no overlap handling). Bits in
// dst outside the target span are preserved. Byte-aligned spans fall to memcpy;
// otherwise 32 bits are moved per iteration via an ≤5-byte load/mask/store
// window (each iteration touches only bytes the copied bits actually occupy, so
// there is no over-read of either buffer). This replaces the per-entry
// Unpack×3 + Pack×3 that dominated the chunk-rebuild profile (36% of load CPU)
// when copying runs verbatim.
static void CopyBitsAcross(uint8_t* dst, size_t dstBitOffset,
                           const uint8_t* src, size_t srcBitOffset,
                           size_t numBits) {
    if (numBits == 0) return;
    if (((srcBitOffset | dstBitOffset | numBits) & 7) == 0) {
        std::memcpy(dst + dstBitOffset / 8, src + srcBitOffset / 8, numBits / 8);
        return;
    }
    size_t remaining = numBits;
    size_t sBit = srcBitOffset;
    size_t dBit = dstBitOffset;
    while (remaining > 0) {
        const size_t chunk = remaining < 32 ? remaining : 32;
        const uint64_t chunkMask = (1ULL << chunk) - 1;  // chunk <= 32, no UB

        const size_t sByte = sBit / 8;
        const size_t sOff = sBit % 8;
        const size_t nread = (sOff + chunk + 7) / 8;      // <= 5
        uint64_t sword = 0;
        for (size_t i = 0; i < nread; ++i)
            sword |= static_cast<uint64_t>(src[sByte + i]) << (i * 8);
        const uint64_t bits = (sword >> sOff) & chunkMask;

        const size_t dByte = dBit / 8;
        const size_t dOff = dBit % 8;
        const size_t nwrite = (dOff + chunk + 7) / 8;     // <= 5
        uint64_t dword = 0;
        for (size_t i = 0; i < nwrite; ++i)
            dword |= static_cast<uint64_t>(dst[dByte + i]) << (i * 8);
        dword = (dword & ~(chunkMask << dOff)) | (bits << dOff);
        for (size_t i = 0; i < nwrite; ++i)
            dst[dByte + i] = static_cast<uint8_t>((dword >> (i * 8)) & 0xFF);

        sBit += chunk;
        dBit += chunk;
        remaining -= chunk;
    }
}

uint32_t TRLMap::LevelForGlobalSlotInLayout(uint64_t global_slot,
                                            const std::vector<LevelState>& lv) const {
    for (uint32_t i = 0; i < static_cast<uint32_t>(lv.size()); ++i) {
        const uint64_t end = lv[i].baseSlot + lv[i].slotCount;
        if (global_slot >= lv[i].baseSlot && global_slot < end) return i;
    }
    return lv.empty() ? 0 : static_cast<uint32_t>(lv.size() - 1);
}

uint32_t TRLMap::LevelForChunkIdxInLayout(uint64_t chunk_idx,
                                         const std::vector<LevelState>& lv) const {
    if (lv.empty()) return 0;
    for (uint32_t i = 0; i < static_cast<uint32_t>(lv.size()); ++i) {
        if (chunk_idx >= lv[i].baseChunk && chunk_idx < lv[i].baseChunk + lv[i].chunkCount) return i;
    }
    return static_cast<uint32_t>(lv.size() - 1);
}

bool TRLMap::LevelHasPendingShift(size_t level_index) const {
    RcuReadGuard rcu;
    const Layout* lay = rcu_dereference(layout_);
    return lay != nullptr && MigrationForLevel(*lay, level_index) != nullptr &&
           MigrationForLevel(*lay, level_index)->modified_level == level_index;
}


bool TRLMap::SplitRepackWidenedChunk(Layout& snap, MigrationState& mig,
                                     size_t level_index, uint64_t cidx,
                                     const PublishedSplitInsertion* insertion) {
    const LevelState& old_lv = snap.levels[level_index];
    const LevelState& new_lv = mig.staging_levels[level_index];
    Chunk& ch = ChunkAt(snap, cidx);
    const uint32_t ec = ch.elementCount;
    const uint64_t local_i = cidx - old_lv.baseChunk;
    const uint32_t bsp_old = old_lv.cfg.bitSpacePower;
    const uint32_t bsp_new = new_lv.cfg.bitSpacePower;
    // A K-only increase has one successor with identical slots. It uses the
    // same parent authority/locking and bounded packed-copy path.
    if (bsp_new < bsp_old) std::abort();
    const uint32_t promoted_bits = bsp_new - bsp_old;
    if (insertion != nullptr && (promoted_bits != 1 ||
        insertion->hashes == nullptr || insertion->count == 0 || ec == 0))
        return false;
    // Lazy quotient jumps are capped by WidenLevelBitspace so a parent has a
    // fixed maximum number of children. Keeping this assertion at the mutation
    // boundary prevents an accidental future caller from turning a single
    // parent copy into topology-sized temporary metadata.
    if (promoted_bits > kMaxLazyWidenBitsPerMigration) {
        std::abort();
    }
    const uint64_t fanout = uint64_t{1} << promoted_bits;
    if (local_i > (UINT64_MAX - new_lv.baseChunk) / fanout)
        std::abort();
    const uint64_t gc0 = new_lv.baseChunk + fanout * local_i;
    if (gc0 < new_lv.baseChunk ||
        gc0 - new_lv.baseChunk > new_lv.chunkCount ||
        fanout > new_lv.chunkCount - (gc0 - new_lv.baseChunk)) {
        std::abort();
    }

    // The lookahead field may resize across a widen (uniform output space:
    // la_new = K_target - bsp_new). Unpack with the parent's field, pack with
    // the child's; kept widths are always <= la_field_new (each entry loses its
    // promoted prefix, and growth only adds zero-padded positions above).
    const uint8_t la_field_old = old_lv.cfg.lookaheadBits;
    const uint8_t la_field_new = new_lv.cfg.lookaheadBits;
    const uint8_t vb = old_lv.cfg.valueBits;
    const uint32_t bpe_old = old_lv.bitsPerEntry;
    const uint32_t bpe_new = new_lv.bitsPerEntry;
    const uint64_t promoted_mask = (uint64_t{1} << promoted_bits) - 1ULL;

    // Scope-lifetime pin on the parent stream: released on every exit,
    // including the child-allocation throw path (widen abort handles it).
    EntriesPin parentPin(ch.entries_handle);
    uint8_t* src = parentPin.ptr;
    if (src == nullptr) return insertion == nullptr;

    if (insertion != nullptr) {
        // Keep the original sparse/high-fanout descriptor and overlap bounds:
        // this specialization only expands two already-nonempty children.
        bool lower = false, upper = false;
        for (size_t i = 0; i < ch.bitmap.size() / 2; ++i) lower |= ch.bitmap[i] != 0;
        for (size_t i = ch.bitmap.size() / 2; i < ch.bitmap.size(); ++i) upper |= ch.bitmap[i] != 0;
        if (!lower || !upper) return false;
        if (insertion->value < new_lv.cfg.valueMin ||
            insertion->value > new_lv.cfg.valueMax ||
            (insertion->append_to_run && !new_lv.cfg.alt_width_active))
            return false;
    }

    // ── Pass 1: obtain exact sparse child sizes. Old slot s expands to
    // (s << promoted_bits) | prefix. At up to ten promoted bits, every
    // successor slot from one old run is in the SAME child: child identity
    // depends only on s, not on any packed lookahead/value. Count run lengths
    // from continuation bits instead of decoding every route's prefix here.
    // Larger jumps use prefix-aware counting below. Both retain the same fixed
    // counters and four-byte/run-entry ordering workspace, with no route-sized
    // decoded copy. Only actual children need initialization (usually two),
    // not all 4096 entries of the maximum-jump stack arrays for every parent.
    std::array<uint32_t, kMaxLazyWidenFanout> child_counts;
    std::fill_n(child_counts.begin(), static_cast<size_t>(fanout), 0);
    uint32_t max_run = 0;
    uint32_t entry_idx = 0;
    for (uint64_t bit_off = 0;
         bit_off < kTrlSlotsPerChunk && entry_idx < ec; ++bit_off) {
        if ((ch.bitmap[bit_off / 8] & (1U << (bit_off % 8))) == 0)
            continue;
        const uint32_t run_start = entry_idx;
        while (entry_idx < ec) {
            const size_t ebo = static_cast<size_t>(entry_idx) * bpe_old;
            if (promoted_bits > kTrlSlotsPerChunkLog2) {
                const uint64_t la = UnpackBits(src, ebo + 1, la_field_old);
                const uint64_t vl = UnpackBits(
                    src, ebo + 1 + la_field_old, vb);
                if (vl >= old_lv.value_widths.size()) std::abort();
                const uint8_t w = old_lv.value_widths[static_cast<size_t>(vl)];
                if (w < promoted_bits || w > la_field_old) std::abort();
                const uint64_t prefix =
                    (la >> (w - promoted_bits)) & promoted_mask;
                const uint64_t expanded = (bit_off << promoted_bits) | prefix;
                const uint64_t child_local =
                    expanded >> kTrlSlotsPerChunkLog2;
                if (child_local >= fanout) std::abort();
                if (child_counts[child_local] == UINT32_MAX) std::abort();
                ++child_counts[child_local];
            }
            const uint64_t cont = UnpackBits(src, ebo, 1);
            ++entry_idx;
            if (cont == 1) break;
        }
        const uint32_t run_size = entry_idx - run_start;
        if (promoted_bits <= kTrlSlotsPerChunkLog2) {
            const uint64_t child_local =
                bit_off >> (kTrlSlotsPerChunkLog2 - promoted_bits);
            if (child_local >= fanout ||
                run_size > UINT32_MAX - child_counts[child_local]) {
                std::abort();
            }
            child_counts[child_local] += run_size;
        }
        max_run = std::max(max_run, run_size);
    }
    if (entry_idx != ec) {
        LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
            log << "[trlmap] FATAL widen-split parent stream mismatch: parent="
                      << cidx << " decoded=" << entry_idx << " ec=" << ec
                      << " level=" << level_index << std::endl;
        });
        std::abort();
    }

    uint64_t fused_bytes = 0;
    uint64_t fused_limit = 0;
    if (insertion != nullptr) {
        for (size_t i = 0; i < insertion->count; ++i) {
            const uint64_t local = insertion->hashes[i] >> (64 - bsp_new);
            const uint64_t child = local >> kTrlSlotsPerChunkLog2;
            if (child < fanout * local_i || child >= fanout * (local_i + 1))
                std::abort();
            const size_t offset = static_cast<size_t>(child - fanout * local_i);
            if (child_counts[offset] == UINT32_MAX) return false;
            ++child_counts[offset];
        }
        // Same fixed counters, same two descriptors, same max-run ordering
        // vector. No hash/decoded-entry copy is added. Charge exact allocator
        // blocks and handles BEFORE allocating either final child. The bound
        // is the existing lazy-parent overlap plus only the packed payload
        // floor of this parent's newcomers, a subset of the batch's already
        // admitted RouteDestinationDebtUpperBound (including its rounding).
        using Wide = unsigned __int128;
        Wide actual = kMaxLazyWidenFanout * (sizeof(uint32_t) + sizeof(uint16_t));
        actual += 2u * 32u + Wide{max_run} * sizeof(uint32_t);
        for (size_t i = 0; i < 2; ++i) {
            actual += TrlEntriesRequestBlockSize(HeapAllocationSize(child_counts[i], bpe_new));
            actual += TrlEntriesHandleSlotBytes();
        }
        const Wide limit = Wide{LazyWidenParentTransientUpperBound(ec, bpe_new, 2)} +
            Wide{insertion->count} * bpe_new / 8u;
        if (actual > limit || actual > UINT64_MAX || limit > UINT64_MAX) return false;
        fused_bytes = static_cast<uint64_t>(actual);
        fused_limit = static_cast<uint64_t>(limit);
    }

    struct ChildOutput {
        uint64_t local = 0;
        uint32_t count = 0;
        uint32_t out = 0;
        uint8_t* dst = nullptr;
        bool locked = false;
    };
    static_assert(sizeof(ChildOutput) <= 32, "lazy child descriptor exceeds overlap charge");
    std::vector<ChildOutput> children;
    children.reserve(static_cast<size_t>(std::min<uint64_t>(fanout, ec)));
    std::array<uint16_t, kMaxLazyWidenFanout> child_position;
    std::fill_n(child_position.begin(), static_cast<size_t>(fanout), UINT16_MAX);
    for (uint64_t local = 0; local < fanout; ++local) {
        if (child_counts[local] == 0) continue;
        if (children.size() >= UINT16_MAX) std::abort();
        child_position[local] = static_cast<uint16_t>(children.size());
        children.push_back(ChildOutput{
            local, child_counts[local], 0, nullptr, false});
    }
    // Preallocate the only pass-2 scratch before taking staging locks.
    std::vector<uint32_t> order(max_run);

    auto entry_prefix = [&](uint32_t index) {
        const size_t ebo = static_cast<size_t>(index) * bpe_old;
        const uint64_t la = UnpackBits(src, ebo + 1, la_field_old);
        const uint64_t vl = UnpackBits(
            src, ebo + 1 + la_field_old, vb);
        if (vl >= old_lv.value_widths.size()) std::abort();
        const uint8_t width =
            old_lv.value_widths[static_cast<size_t>(vl)];
        if (width < promoted_bits || width > la_field_old) std::abort();
        return (la >> (width - promoted_bits)) & promoted_mask;
    };

    auto release_child_locks = [&]() {
        for (ChildOutput& output : children) {
            if (!output.locked) continue;
            const uint64_t gc = gc0 + output.local;
            Chunk& child = StagingChunkForWrite(mig, gc);
            if (output.dst != nullptr) {
                ReleaseEntries(child.entries_handle);
                output.dst = nullptr;
            }
            UnlockStagingChunk(mig, gc);
            output.locked = false;
        }
    };

    // Allocate every nonempty child exactly. No possible child is allocated
    // merely because it exists in the enlarged quotient address space.
    try {
        for (ChildOutput& output : children) {
            const uint64_t gc = gc0 + output.local;
            // A failed attachment owns no child lock or Chunk. Keep it out
            // of the partial-child cleanup, which visits attached children
            // only. The unretired parent keeps this staging store alive.
            if (EnsureStagingSegment(mig, gc) == nullptr)
                throw std::bad_alloc();
            LockStagingChunk(mig, gc);
            output.locked = true;
            Chunk& child = StagingChunkAt(mig, gc);
            if (child.entries_handle != 0 || child.elementCount != 0)
                std::abort();
            child.bitmap = {};
            const size_t heap = HeapAllocationSize(output.count, bpe_new);
            TrlStoreEntriesHandle(child, TrlEntriesAlloc(heap));
            if (child.entries_handle == 0) throw std::bad_alloc();
            TrlChunkSetEntriesCapacity(child, heap);
            output.dst = PinEntries(child.entries_handle);
            std::memset(output.dst, 0, heap);
        }
    } catch (...) {
        // No authority has changed. Roll back every partial child allocation
        // under its lock, leaving the old parent and retry path intact.
        for (ChildOutput& output : children) {
            if (!output.locked) continue;
            Chunk& child = StagingChunkForWrite(mig, gc0 + output.local);
            if (output.dst != nullptr) {
                ReleaseEntries(child.entries_handle);
                output.dst = nullptr;
            }
            if (child.entries_handle != 0) TrlEntriesFree(child.entries_handle);
            TrlStoreEntriesHandle(child, 0);
            TrlChunkSetEntriesCapacity(child, 0);
            TrlStoreElementCount(child, 0);
            child.bitmap = {};
        }
        release_child_locks();
        throw;
    }

    size_t incoming_pos = 0;
    auto emit_incoming_before = [&](uint64_t boundary, bool include_equal) {
        if (insertion == nullptr) return;
        while (incoming_pos < insertion->count) {
            const uint64_t local_slot = insertion->hashes[incoming_pos] >> (64 - bsp_new);
            if (local_slot > boundary || (!include_equal && local_slot == boundary)) break;
            const uint64_t local_child = (local_slot >> kTrlSlotsPerChunkLog2) - fanout * local_i;
            if (local_child >= fanout || child_position[local_child] == UINT16_MAX) std::abort();
            ChildOutput& output = children[child_position[local_child]];
            Chunk& child = StagingChunkForWrite(mig, gc0 + local_child);
            const uint64_t slot = local_slot & (kTrlSlotsPerChunk - 1u);
            const size_t begin = incoming_pos;
            do { ++incoming_pos; } while (incoming_pos < insertion->count &&
                (insertion->hashes[incoming_pos] >> (64 - bsp_new)) == local_slot);
            // Append may extend the resident subrun just emitted. Prepend
            // emits newcomers first; the following resident subrun will clear
            // their temporary runend in the same way.
            if ((child.bitmap[slot / 8] & (1u << (slot % 8))) != 0) {
                if (output.out == 0) std::abort();
                PackBits(output.dst, static_cast<size_t>(output.out - 1) * bpe_new, 0, 1);
            }
            const uint64_t value_local = insertion->value - new_lv.cfg.valueMin;
            const uint8_t width = std::min<uint8_t>(
                new_lv.value_widths[static_cast<size_t>(value_local)], la_field_new);
            for (size_t ordinal = begin; ordinal < incoming_pos; ++ordinal) {
                const size_t index = insertion->append_to_run
                    ? ordinal : incoming_pos - 1u - (ordinal - begin);
                const uint64_t full_la = ExtractLookahead(insertion->hashes[index],
                    static_cast<uint8_t>(bsp_new), la_field_new, lookaheadConsumed_);
                const uint64_t stored_la = la_field_new == 0
                    ? 0 : full_la >> (la_field_new - width);
                const size_t off = static_cast<size_t>(output.out++) * bpe_new;
                PackBits(output.dst, off, ordinal + 1u == incoming_pos ? 1u : 0u, 1);
                PackBits(output.dst, off + 1, stored_la, la_field_new);
                PackBits(output.dst, off + 1 + la_field_new, value_local, vb);
            }
            child.bitmap[slot / 8] |= static_cast<uint8_t>(1u << (slot % 8));
        }
    };

    // ── Pass 2: one parent walk. A one-bit split whose old entries fit in
    // uint32_t reuses the SAME four-byte/max-run workspace for packed payloads,
    // not indices: load every resident once, then stably emit prefix 0 and 1.
    // The temporary word's old runend is dead after run discovery and carries
    // its promoted prefix instead. This removes both comparison sorting and
    // the second packed LA/value decode, without another record-sized array.
    // Wider/multi-bit layouts retain the original (prefix,index) sort below.
    const bool packed_one_bit = promoted_bits == 1 && bpe_old <= 32;
    entry_idx = 0;
    for (uint64_t bit_off = 0;
         bit_off < kTrlSlotsPerChunk && entry_idx < ec; ++bit_off) {
        if ((ch.bitmap[bit_off / 8] & (1U << (bit_off % 8))) == 0)
            continue;
        const uint32_t run_start = entry_idx;
        if (packed_one_bit) {
            uint32_t prefix_counts[2] = {0, 0};
            const uint64_t old_la_mask = (uint64_t{1} << la_field_old) - 1u;
            while (entry_idx < ec) {
                const uint64_t packed = detail::LoadPackedRouteWord(
                    src, static_cast<size_t>(entry_idx) * bpe_old, bpe_old);
                const uint64_t la = (packed >> 1u) & old_la_mask;
                const uint64_t vl = packed >> (1u + la_field_old);
                if (vl >= old_lv.value_widths.size()) std::abort();
                const uint8_t width = old_lv.value_widths[static_cast<size_t>(vl)];
                if (width < 1 || width > la_field_old) std::abort();
                const uint32_t prefix = static_cast<uint32_t>((la >> (width - 1u)) & 1u);
                if (entry_idx - run_start >= order.size()) std::abort();
                order[entry_idx - run_start] =
                    (static_cast<uint32_t>(packed) & ~uint32_t{1}) | prefix;
                ++prefix_counts[prefix];
                ++entry_idx;
                if ((packed & 1u) != 0) break;
            }
            const uint32_t run_size = entry_idx - run_start;
            for (uint32_t prefix = 0; prefix < 2; ++prefix) {
                if (prefix_counts[prefix] == 0) continue;
                const uint64_t expanded = (bit_off << 1u) | prefix;
                const uint64_t boundary =
                    (local_i * fanout << kTrlSlotsPerChunkLog2) + expanded;
                if (insertion != nullptr)
                    emit_incoming_before(boundary, !insertion->append_to_run);
                const uint64_t child_local = expanded >> kTrlSlotsPerChunkLog2;
                if (child_local >= fanout || child_position[child_local] == UINT16_MAX)
                    std::abort();
                ChildOutput& output = children[child_position[child_local]];
                Chunk& child = StagingChunkForWrite(mig, gc0 + child_local);
                const uint64_t slot = expanded & (kTrlSlotsPerChunk - 1u);
                if (insertion != nullptr &&
                    (child.bitmap[slot / 8u] & (1u << (slot % 8u))) != 0) {
                    if (output.out == 0) std::abort();
                    PackBits(output.dst, static_cast<size_t>(output.out - 1u) * bpe_new, 0, 1);
                }
                uint32_t remaining = prefix_counts[prefix];
                for (uint32_t j = 0; j < run_size; ++j) {
                    const uint64_t packed = order[j];
                    if ((packed & 1u) != prefix) continue;
                    const uint64_t vl = packed >> (1u + la_field_old);
                    const uint8_t kept_width =
                        old_lv.value_widths[static_cast<size_t>(vl)] - 1u;
                    const uint64_t la_kept = (packed >> 1u) &
                        ((uint64_t{1} << kept_width) - 1u);
                    const size_t off = static_cast<size_t>(output.out++) * bpe_new;
                    --remaining;
                    if (bpe_new <= 64) {
                        const uint64_t value_field = vb == 0 ? 0 : vl << (1u + la_field_new);
                        detail::StorePackedRouteWord(output.dst, off,
                            static_cast<uint64_t>(remaining == 0) |
                                (la_kept << 1u) | value_field, bpe_new);
                    } else {
                        PackBits(output.dst, off, remaining == 0, 1);
                        PackBits(output.dst, off + 1u, la_kept, la_field_new);
                        PackBits(output.dst, off + 1u + la_field_new, vl, vb);
                    }
                }
                if (remaining != 0) std::abort();
                child.bitmap[slot / 8u] |= static_cast<uint8_t>(1u << (slot % 8u));
                if (insertion != nullptr && insertion->append_to_run)
                    emit_incoming_before(boundary, true);
            }
            continue;
        }
        while (entry_idx < ec) {
            const uint64_t cont = UnpackBits(
                src, static_cast<size_t>(entry_idx) * bpe_old, 1);
            ++entry_idx;
            if (cont == 1) break;
        }
        const uint32_t run_size = entry_idx - run_start;
        const auto order_layout = promoted_bits == 0
            ? detail::PackedRouteRunOrder{0, 0, false}
            : detail::SortPackedRouteRunIndices(
                  order.data(), run_size, promoted_bits,
                  [&](uint32_t relative) { return entry_prefix(run_start + relative); });
        // Field-only growth does not reorder slots or entries. Avoid sorting
        // equal prefixes or repeatedly decoding resident fields just to copy.
        if (promoted_bits == 0)
            std::iota(order.begin(), order.begin() + run_size, uint32_t{0});
        auto ordered_prefix = [&](uint32_t j) {
            if (promoted_bits == 0) return uint64_t{0};
            return order_layout.encoded
                ? static_cast<uint64_t>(order[j] >> order_layout.index_bits)
                : entry_prefix(run_start + order_layout.Index(order[j]));
        };

        for (uint32_t j = 0; j < run_size; ++j) {
            const uint32_t i = run_start + order_layout.Index(order[j]);
            const uint64_t prefix = ordered_prefix(j);
            const uint64_t expanded =
                (bit_off << promoted_bits) | prefix;
            const bool start_subrun = insertion != nullptr &&
                (j == 0 || ordered_prefix(j - 1) != prefix);
            if (insertion != nullptr && start_subrun) {
                emit_incoming_before((local_i * fanout << kTrlSlotsPerChunkLog2) + expanded,
                                     !insertion->append_to_run);
            }
            const uint64_t child_local =
                expanded >> kTrlSlotsPerChunkLog2;
            if (child_local >= fanout ||
                child_position[child_local] == UINT16_MAX) {
                std::abort();
            }
            ChildOutput& output = children[child_position[child_local]];
            if (insertion != nullptr && start_subrun) {
                const uint64_t slot = expanded & (kTrlSlotsPerChunk - 1u);
                Chunk& child = StagingChunkForWrite(mig, gc0 + child_local);
                if ((child.bitmap[slot / 8] & (1u << (slot % 8))) != 0) {
                    if (output.out == 0) std::abort();
                    PackBits(output.dst, static_cast<size_t>(output.out - 1) * bpe_new, 0, 1);
                }
            }
            const size_t ebo = static_cast<size_t>(i) * bpe_old;
            const uint64_t la = UnpackBits(src, ebo + 1, la_field_old);
            const uint64_t vl = UnpackBits(
                src, ebo + 1 + la_field_old, vb);
            const uint8_t w = old_lv.value_widths[static_cast<size_t>(vl)];
            const uint32_t kept_width = w - promoted_bits;
            const uint64_t kept_mask = kept_width == 0
                ? 0ULL : (uint64_t{1} << kept_width) - 1ULL;
            const uint64_t la_kept = la & kept_mask;
            const size_t off = static_cast<size_t>(output.out) * bpe_new;
            if (la_field_new > 0)
                PackBits(output.dst, off + 1, la_kept, la_field_new);
            PackBits(output.dst, off + 1 + la_field_new, vl, vb);
            ++output.out;

            const bool end_subrun =
                j + 1 == run_size || ordered_prefix(j + 1) != prefix;
            if (end_subrun) {
                PackBits(output.dst,
                         static_cast<size_t>(output.out - 1) * bpe_new,
                         1, 1);
                const uint64_t child_slot =
                    expanded & (kTrlSlotsPerChunk - 1ULL);
                const uint64_t gc = gc0 + output.local;
                Chunk& child = StagingChunkForWrite(mig, gc);
                child.bitmap[child_slot / 8] |= static_cast<uint8_t>(
                    1U << (child_slot % 8));
                if (insertion != nullptr && insertion->append_to_run) {
                    emit_incoming_before((local_i * fanout << kTrlSlotsPerChunkLog2) + expanded,
                                         true);
                }
            }
        }
    }
    emit_incoming_before(UINT64_MAX, true);

    uint64_t total_out = 0;
    for (ChildOutput& output : children) {
        total_out += output.out;
        if (output.out != output.count) std::abort();
        const uint64_t gc = gc0 + output.local;
        Chunk& child = StagingChunkForWrite(mig, gc);
        TrlStoreElementCount(child, output.out);
        if (!ValidateChunkLocked(child, bpe_new, "widen-split-child", gc, diagnostics_.context()))
            std::abort();
    }
    if (total_out != uint64_t{ec} + (insertion == nullptr ? 0u : insertion->count) ||
        (insertion != nullptr && incoming_pos != insertion->count)) {
        LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
            log << "[trlmap] FATAL widen-split dropped entries: parent="
                      << cidx << " ec=" << ec << " output=" << total_out
                      << " promoted_bits=" << promoted_bits
                      << " level=" << level_index << std::endl;
        });
        std::abort();
    }
    if (insertion != nullptr && insertion->stats != nullptr) {
        auto& stats = *insertion->stats;
        ++stats.split_fused_parents;
        stats.split_fused_newcomers += insertion->count;
        stats.split_fused_resident_entries += ec;
        stats.split_fused_peak_bytes = std::max(stats.split_fused_peak_bytes, fused_bytes);
        stats.split_fused_limit_bytes = std::max(stats.split_fused_limit_bytes, fused_limit);
        stats.resident_entries_read += ec;
        stats.result_entries_written += total_out;
        for (const auto& output : children)
            stats.allocated_bytes += HeapAllocationSize(output.count, bpe_new);
    }
    release_child_locks();
    return true;
}

void TRLMap::RegisterMigrationTransient(MigrationState& migration) {
    // Called only by the layout writer before this lazy state is published.
    // Capture this level's existing allowance once, not an O(levels) population
    // scan at every old-parent copy. Concurrent migrations share the maximum
    // capture rather than receiving another minimum or summing populations.
    const uint32_t li = migration.modified_level;
    if (!migration.lazy_regeneration_widen || li >= kTrlMaxLevels ||
        migration.transient_credit_limit != 0) std::abort();
    migration.transient_credit_limit = MigrationTransientLimitBytes(
        level_packed_entry_counts_[li].load(std::memory_order_acquire));
    if (migration_credit_active_ == 0) {
        if (migration_credit_live_.load(std::memory_order_acquire) != 0)
            std::abort();
        migration_credit_limit_.store(migration.transient_credit_limit,
                                      std::memory_order_release);
    } else {
        const uint64_t limit = migration_credit_limit_.load(std::memory_order_relaxed);
        migration_credit_limit_.store(std::max(limit, migration.transient_credit_limit),
                                      std::memory_order_release);
    }
    ++migration_credit_active_;
    lazy_widen_drain_limit_bytes_.store(
        migration_credit_limit_.load(std::memory_order_relaxed),
        std::memory_order_relaxed);
}

void TRLMap::UnregisterMigrationTransient(MigrationState& migration) noexcept {
    // Retirement holds exclusive geometry admission (or is terminal), so every
    // remaining reservation has drained. Recompute the maximum CURRENT active
    // capture at this rare writer boundary, never once per copied parent.
    if (migration.transient_credit_limit == 0) return;
    if (migration_credit_active_ == 0 ||
        migration.transient_credit_live.load(std::memory_order_acquire) != 0 ||
        migration_credit_live_.load(std::memory_order_acquire) != 0)
        std::abort();
    --migration_credit_active_;
    migration.transient_credit_limit = 0;
    uint64_t limit = 0;
    if (layout_ != nullptr) {
        for (const auto& level : layout_->levels) {
            const auto* active = level.migration;
            if (active != nullptr && active != &migration)
                limit = std::max(limit, active->transient_credit_limit);
        }
    }
    migration_credit_limit_.store(limit, std::memory_order_release);
}

bool TRLMap::TryReserveMigrationTransient(MigrationState& migration, uint64_t bytes) {
    if (bytes == 0) return true;
    const uint64_t limit = migration_credit_limit_.load(std::memory_order_acquire);
    if (bytes == UINT64_MAX || bytes > limit) {
        throw std::length_error("TRLMap parent exceeds the captured migration allowance");
    }
    uint64_t live = migration_credit_live_.load(std::memory_order_relaxed);
    for (;;) {
        if (live > limit - bytes) {
            migration.transient_credit_deferrals.fetch_add(1, std::memory_order_relaxed);
            return false;
        }
        if (migration_credit_live_.compare_exchange_weak(
                live, live + bytes, std::memory_order_acq_rel,
                std::memory_order_relaxed)) break;
    }
    const uint64_t local = migration.transient_credit_live.fetch_add(
        bytes, std::memory_order_relaxed) + bytes;
    auto maximum = [](std::atomic<uint64_t>& target, uint64_t value) {
        uint64_t current = target.load(std::memory_order_relaxed);
        while (value > current && !target.compare_exchange_weak(
                   current, value, std::memory_order_relaxed)) {}
    };
    maximum(migration.transient_credit_peak, local);
    maximum(migration.transient_credit_max_parent, bytes);
    maximum(lazy_widen_drain_peak_bytes_, live + bytes);
    return true;
}

void TRLMap::WaitForMigrationTransient(uint64_t generation) {
    // Only the actually saturated demand path enters this mutex. A release
    // increments the generation before inspecting waiters; the SC handshake
    // makes a release either visible to the predicate or responsible for a
    // notification after this wait atomically drops its mutex. There are no
    // parent/chunk locks held here, and credit holders never need a layout
    // publication or RCU grace period in order to release their reservation.
    std::unique_lock<std::mutex> wait(migration_credit_wait_mutex_);
    migration_credit_waiters_.fetch_add(1, std::memory_order_seq_cst);
    migration_credit_cv_.wait(wait, [&] {
        return migration_credit_generation_.load(std::memory_order_seq_cst) != generation;
    });
    migration_credit_waiters_.fetch_sub(1, std::memory_order_seq_cst);
}

void TRLMap::ReleaseMigrationTransient(MigrationState& migration, uint64_t bytes) noexcept {
    if (bytes == 0) return;
    const uint64_t local = migration.transient_credit_live.fetch_sub(
        bytes, std::memory_order_relaxed);
    const uint64_t live = migration_credit_live_.fetch_sub(bytes, std::memory_order_release);
    if (local < bytes || live < bytes) std::abort();
    migration_credit_generation_.fetch_add(1, std::memory_order_seq_cst);
    if (migration_credit_waiters_.load(std::memory_order_seq_cst) != 0) {
        std::lock_guard<std::mutex> wait(migration_credit_wait_mutex_);
        migration_credit_cv_.notify_all();
    }
}

bool TRLMap::MigrateLazyWidenParentWidthFrozen(
    const Layout& lay, uint32_t level_idx, uint64_t old_chunk_idx,
    bool demand, const PublishedSplitInsertion* insertion) {
    MigrationState* mig = MigrationForLevel(lay, level_idx);
    if (mig == nullptr || !mig->lazy_regeneration_widen ||
        mig->modified_level != level_idx ||
        !MigrationTracks(lay, mig, old_chunk_idx)) return false;
    if (mig->lazy_narrow) {
        if (insertion != nullptr) std::abort();
        return MigrateLazyNarrowPairWidthFrozen(lay, level_idx, old_chunk_idx, demand);
    }
    if (MigrationAuthority(lay, mig, old_chunk_idx) == 0) return false;

    const auto begin = std::chrono::steady_clock::now();
    for (;;) {
        // A background wave must not retain map-wide shared admission behind
        // an unrelated busy parent. Demand callers retain same-parent waiting.
        if (demand) LockLayoutChunk(lay, old_chunk_idx);
        else if (!TryLockLayoutChunk(lay, old_chunk_idx)) return false;
        struct ParentLock {
            const Layout& layout;
            uint64_t chunk;
            bool held = true;
            ~ParentLock() { if (held) TRLMap::UnlockLayoutChunk(layout, chunk); }
            void Release() {
                TRLMap::UnlockLayoutChunk(layout, chunk);
                held = false;
            }
        } parent_lock{lay, old_chunk_idx};
        if (MigrationAuthority(lay, mig, old_chunk_idx) == 0) return false;
        Chunk* parent = LoadLayoutChunk(lay, old_chunk_idx);
        if (insertion != nullptr && (parent == nullptr || parent->elementCount == 0))
            return false;
        uint64_t reserve = 0;
        if (parent != nullptr && parent->elementCount != 0) {
            const auto& old = lay.levels[level_idx];
            const auto& successor = mig->staging_levels[level_idx];
            const uint64_t fanout = uint64_t{1} <<
                (successor.cfg.bitSpacePower - old.cfg.bitSpacePower);
            reserve = LazyWidenParentTransientUpperBound(
                parent->elementCount, successor.bitsPerEntry, fanout);
            if (insertion != nullptr) {
                // The fused kernel proves its full child/scratch footprint
                // against the resident bound plus this newcomer's packed
                // floor before allocating. Charge that complete bound here
                // too, including standalone callers without a compaction
                // debt gate. If fusion cannot fit, its unchanged plain-split
                // and insertion fallback remains available.
                const unsigned __int128 fused =
                    static_cast<unsigned __int128>(reserve) +
                    static_cast<unsigned __int128>(insertion->count) *
                        successor.bitsPerEntry / 8u;
                if (fused > migration_credit_limit_.load(std::memory_order_acquire))
                    return false;
                reserve = static_cast<uint64_t>(fused);
            }
        }
        // Capture BEFORE attempting admission; a racing release cannot be
        // lost between the failed CAS and the saturated-path registration.
        const uint64_t generation = migration_credit_generation_.load(std::memory_order_seq_cst);
        if (!TryReserveMigrationTransient(*mig, reserve)) {
            parent_lock.Release();
            if (!demand) return false;
            WaitForMigrationTransient(generation);
            continue; // authority and exact counts may have changed
        }
        MigrationTransientReservation reservation(*this, *mig, reserve);
        if (parent != nullptr && parent->elementCount != 0 &&
            !SplitRepackWidenedChunk(const_cast<Layout&>(lay), *mig, level_idx,
                                    old_chunk_idx, insertion)) return false;

        // OLD remains authoritative under its lock until all children exist.
        // No publication or reclaim wait lies between admission and release.
        RetireMigrationChunk(lay, mig, old_chunk_idx);
        if (parent != nullptr) {
            if (parent->entries_handle != 0) TrlEntriesFree(parent->entries_handle);
            TrlStoreEntriesHandle(*parent, 0);
            TrlChunkSetEntriesCapacity(*parent, 0);
            TrlStoreElementCount(*parent, 0);
            parent->bitmap = {};
        }
        mig->flips.fetch_add(1, std::memory_order_release);
        parent_lock.Release();
        (void)CompleteMigrationChunkStorageRelease(lay, mig, old_chunk_idx);
        if (demand) {
            mig->demand_flips.fetch_add(1, std::memory_order_relaxed);
            mig->demand_split_ns.fetch_add(static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now() - begin).count()),
                std::memory_order_relaxed);
        }
        return true;
    }
}

bool TRLMap::MigrateLazyNarrowPairWidthFrozen(
    const Layout& lay, uint32_t level_idx, uint64_t old_chunk_idx,
    bool demand) {
    MigrationState* mig = MigrationForLevel(lay, level_idx);
    if (mig == nullptr || !mig->lazy_narrow || mig->modified_level != level_idx ||
        !MigrationTracks(lay, mig, old_chunk_idx)) return false;
    const uint64_t local = (old_chunk_idx - lay.levels[level_idx].baseChunk) & ~uint64_t{1};
    const uint64_t first = lay.levels[level_idx].baseChunk + local;
    const uint64_t second = first + 1;
    if (!MigrationTracks(lay, mig, second)) std::abort();
    const auto begin = std::chrono::steady_clock::now();
    for (;;) {
        if (MigrationAuthority(lay, mig, first) == 0) return false;
        if (demand) LockLayoutChunk(lay, first);
        else if (!TryLockLayoutChunk(lay, first)) return false;
        if (demand) LockLayoutChunk(lay, second);
        else if (!TryLockLayoutChunk(lay, second)) {
            UnlockLayoutChunk(lay, first);
            return false;
        }
        struct PairLock {
            const Layout& layout;
            uint64_t first;
            bool held = true;
            ~PairLock() { if (held) Release(); }
            void Release() {
                TRLMap::UnlockLayoutChunk(layout, first + 1);
                TRLMap::UnlockLayoutChunk(layout, first);
                held = false;
            }
        } pair_lock{lay, first};
        if (MigrationAuthority(lay, mig, first) == 0) {
            if (MigrationAuthority(lay, mig, second) != 0) std::abort();
            return false;
        }
        if (MigrationAuthority(lay, mig, second) == 0) std::abort();
        Chunk* parents[] = {LoadLayoutChunk(lay, first), LoadLayoutChunk(lay, second)};
        const uint64_t count =
            (parents[0] == nullptr ? 0 : uint64_t{parents[0]->elementCount}) +
            (parents[1] == nullptr ? 0 : uint64_t{parents[1]->elementCount});
        if (count > UINT32_MAX) std::abort();
        const uint64_t reserve = LazyWidenParentTransientUpperBound(
            static_cast<uint32_t>(count), mig->staging_levels[level_idx].bitsPerEntry, 1);
        const uint64_t generation = migration_credit_generation_.load(std::memory_order_seq_cst);
        if (!TryReserveMigrationTransient(*mig, reserve)) {
            pair_lock.Release();
            if (!demand) return false;
            WaitForMigrationTransient(generation);
            continue;
        }
        MigrationTransientReservation reservation(*this, *mig, reserve);
        if (count != 0)
            MergeRepackNarrowedChunk(const_cast<Layout&>(lay), *mig, level_idx, local / 2);
        RetireMigrationChunk(lay, mig, first);
        RetireMigrationChunk(lay, mig, second);
        for (Chunk* parent : parents) {
            if (parent == nullptr) continue;
            if (parent->entries_handle != 0) TrlEntriesFree(parent->entries_handle);
            TrlStoreEntriesHandle(*parent, 0);
            TrlChunkSetEntriesCapacity(*parent, 0);
            TrlStoreElementCount(*parent, 0);
            parent->bitmap = {};
        }
        mig->flips.fetch_add(2, std::memory_order_release);
        pair_lock.Release();
        (void)CompleteMigrationChunkStorageRelease(lay, mig, first);
        (void)CompleteMigrationChunkStorageRelease(lay, mig, second);
        if (demand) {
            mig->demand_flips.fetch_add(2, std::memory_order_relaxed);
            mig->demand_split_ns.fetch_add(static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now() - begin).count()),
                std::memory_order_relaxed);
        }
        return true;
    }
}

bool TRLMap::PrepareLazyWidenParentForHashWidthFrozen(
    const Layout& lay, uint32_t level_idx, uint64_t hash) {
    const MigrationState* mig = MigrationForLevel(lay, level_idx);
    if (mig == nullptr || !mig->lazy_regeneration_widen ||
        mig->modified_level != level_idx || level_idx >= lay.levels.size()) {
        return false;
    }
    const LevelState& old = lay.levels[level_idx];
    const uint64_t local = old.cfg.bitSpacePower == 0
        ? 0 : hash >> (64 - old.cfg.bitSpacePower);
    const uint64_t old_chunk =
        TrlSlotChunkIndex(old.baseSlot + local);
    return MigrateLazyWidenParentWidthFrozen(
        lay, level_idx, old_chunk, /*demand=*/true);
}

void TRLMap::PrepareLazyWidenParentsForHashesWidthFrozen(
    const Layout& lay, uint32_t level_idx, const uint64_t* hashes, size_t n) {
    if (hashes == nullptr || n == 0 || MigrationForLevel(lay, level_idx) == nullptr ||
        !MigrationForLevel(lay, level_idx)->lazy_regeneration_widen ||
        MigrationForLevel(lay, level_idx)->modified_level != level_idx ||
        level_idx >= lay.levels.size()) {
        return;
    }
    const LevelState& old = lay.levels[level_idx];
    uint64_t previous = UINT64_MAX;
    for (size_t i = 0; i < n; ++i) {
        const uint64_t local = old.cfg.bitSpacePower == 0
            ? 0 : hashes[i] >> (64 - old.cfg.bitSpacePower);
        const uint64_t old_chunk =
            TrlSlotChunkIndex(old.baseSlot + local);
        if (old_chunk == previous) continue;
        previous = old_chunk;
        (void)MigrateLazyWidenParentWidthFrozen(
            lay, level_idx, old_chunk, /*demand=*/true);
    }
}

void TRLMap::CompleteLazyWidenMigrationLocked(
    Layout* migration_layout, uint32_t level_idx, uint64_t* tail_flips,
    uint64_t* tail_split_ns) {
    if (tail_flips != nullptr) *tail_flips = 0;
    if (tail_split_ns != nullptr) *tail_split_ns = 0;
    if (migration_layout == nullptr || MigrationForLevel(*migration_layout, level_idx) == nullptr ||
        !MigrationForLevel(*migration_layout, level_idx)->lazy_regeneration_widen) {
        return;
    }
    MigrationState* mig = MigrationForLevel(*migration_layout, level_idx);
    if (level_idx >= migration_layout->levels.size()) std::abort();

    // Allocate the final snapshot before changing another parent.  If this
    // small allocation fails, the mixed layout remains valid and retryable.
    auto successor = std::make_unique<Layout>();
    successor->levels.reserve(std::max(mig->staging_levels.size(),
                                       migration_layout->levels.size()));
    successor->bit_space_size = 0;
    const size_t successor_levels = std::max(
        mig->staging_levels.size(), migration_layout->levels.size());
    for (size_t li = 0; li < successor_levels; ++li) {
        // The migration owns only modified_level. Appends and structurally
        // empty mutations on every other level may publish while it runs; use
        // the latest live state for those levels so completion cannot revert
        // independent work. Physical storage is level-local, so rebasing the
        // logical slot/chunk coordinates moves no route bytes.
        LevelState level;
        if (li == level_idx) {
            if (li >= mig->staging_levels.size()) std::abort();
            level = mig->staging_levels[li];
            if (li < migration_layout->levels.size()) {
                level.cfg.read_suppressed =
                    migration_layout->levels[li].cfg.read_suppressed;
                level.cfg.read_suppressed_values =
                    migration_layout->levels[li].cfg.read_suppressed_values;
            }
        } else if (li < migration_layout->levels.size()) {
            level = migration_layout->levels[li];
        } else {
            level = mig->staging_levels[li];
        }
        level.baseSlot = successor->bit_space_size;
        level.baseChunk = level.baseSlot / kTrlSlotsPerChunk;
        successor->bit_space_size += level.slotCount;
        successor->levels.push_back(std::move(level));
    }
    successor->num_chunks = static_cast<size_t>(
        (successor->bit_space_size + kTrlSlotsPerChunk - 1) /
        kTrlSlotsPerChunk);
    successor->levels[level_idx].migration = nullptr;

    // Completion is a publication boundary only. Cold-parent work always
    // executes through bounded shared-admission waves, never under this
    // exclusive layout lock or behind another level's publication.
    if (mig->flips.load(std::memory_order_acquire) != mig->old_num_chunks ||
        mig->transient_credit_live.load(std::memory_order_acquire) != 0)
        std::abort();
    const uint64_t tail = 0;
    const uint64_t tail_ns = 0;

    // Detach the final partial reclaim group before publication. The existing
    // promotion grace period protects both these segment pointers and the old
    // snapshot, avoiding a second synchronize_rcu at completion.
    std::vector<Chunk*> final_old_segments;
    CollectCompletedMigrationSegments(mig, &final_old_segments);
    Layout* published = successor.release();
    rcu_assign_pointer(layout_, published);
    TrlSynchronizeRcu();
    g_seg_frees.fetch_add(final_old_segments.size(),
                          std::memory_order_relaxed);
    for (Chunk* segment : final_old_segments) FreeChunkSegment(segment);

    const uint64_t total_flips = mig->flips.load(std::memory_order_relaxed);
    const uint64_t demand_flips =
        mig->demand_flips.load(std::memory_order_relaxed);
    const uint64_t demand_ns =
        mig->demand_split_ns.load(std::memory_order_relaxed);
    const LevelConfig committed = published->levels[level_idx].cfg;
    FreeLayoutTables(migration_layout);
    mig->num_staging_chunks = 0;
    UnregisterMigrationTransient(*mig);
    FreeMigrationState(mig);
    delete mig;
    delete migration_layout;
    if (tail_flips != nullptr) *tail_flips = tail;
    if (tail_split_ns != nullptr) *tail_split_ns = tail_ns;
    RecordTrlEvent(DebugFlightKind::kTrlLayoutCommit,
                   {static_cast<uint64_t>(level_idx + 1),
                    published->levels.size(), total_flips,
                    committed.bitSpacePower, committed.lookaheadBits,
                    committed.valueMin, committed.valueMax});
    LogDiagnostic(axiom::LogLevel::Info, "routing", [&](std::ostream& log) {
        log << "[trl-lazy-widen-complete] level=" << level_idx
                  << " parents=" << total_flips
                  << " demand=" << demand_flips
                  << " tail=" << tail
                  << " demand_s=" << demand_ns / 1e9
                  << " tail_s=" << tail_ns / 1e9 << std::endl;
    });
}

bool TRLMap::DrainLazyWidenMigration() {
    // Selection retains only physical storage. No layout read-side section,
    // width freeze or map-wide drain ownership spans pool queueing/waiting.
    std::vector<std::pair<uint32_t, std::shared_ptr<LevelStorage>>> ready;
    {
        RcuReadGuard rcu;
        const Layout& lay = *rcu_dereference(layout_);
        const uint32_t count = static_cast<uint32_t>(lay.levels.size());
        const uint32_t start = count == 0 ? 0 :
            migration_drain_next_level_.load(std::memory_order_relaxed) % count;
        for (uint32_t offset = 0; offset < count; ++offset) {
            const uint32_t li = (start + offset) % count;
            const auto* migration = MigrationForLevel(lay, li);
            if (migration != nullptr && migration->lazy_regeneration_widen &&
                !migration->background_drain_held.load(std::memory_order_acquire))
                ready.emplace_back(li, lay.levels[li].storage);
        }
    }
    for (const auto& [li, storage] : ready) {
        std::unique_lock<std::mutex> drain(storage->migration_drain_mutex, std::try_to_lock);
        if (!drain.owns_lock()) continue;
        migration_drain_next_level_.store(li + 1, std::memory_order_relaxed);
        if (DrainLazyWidenMigrationUnlocked(li, storage.get())) return true;
    }
    // Held producers can still finish old segments on demand. Reclamation
    // waits on no width/admission lock and cannot reserve an unrelated drain.
    (void)ReclaimCompletedMigrationSegments();
    return false;
}

bool TRLMap::DrainLazyWidenMigrationUnlocked(
    uint32_t level_idx, const LevelStorage* expected_storage) {
    MigrationState* selected = nullptr; // comparison only outside an RCU guard
    std::shared_ptr<LevelStorage> storage;
    uint64_t first = 0, end = 0, parent_step = 1;
    uint64_t parent_count = 0;
    CompactionRoutePipeline* pipeline =
        migration_route_pipeline_.load(std::memory_order_acquire);
    const size_t configured_workers = pipeline == nullptr ? 1 : pipeline->worker_count();
    {
        RcuReadGuard rcu;
        const Layout& lay = *rcu_dereference(layout_);
        selected = MigrationForLevel(lay, level_idx);
        if (selected == nullptr || !selected->lazy_regeneration_widen ||
            lay.levels[level_idx].storage.get() != expected_storage ||
            selected->background_drain_held.load(std::memory_order_acquire))
            return false;
        storage = lay.levels[level_idx].storage;
        parent_step = selected->lazy_narrow ? 2u : 1u;
        parent_count = selected->old_num_chunks;
        first = selected->background_next_parent;
        if (first >= parent_count) first = 0;
        // One physical segment per configured lane is the existing storage
        // topology, not a new tunable buffer/batch capacity. No wave creates
        // more workers or assumes that queue depth proves concurrent work.
        const uint64_t lanes = std::min<uint64_t>(configured_workers,
            (parent_count + kChunksPerSeg - 1) / kChunksPerSeg);
        const uint64_t parents = lanes * kChunksPerSeg;
        end = first + std::min<uint64_t>(parent_count - first, parents);
        selected->background_next_parent = end == parent_count ? 0 : end;
    }

    const auto begin = std::chrono::steady_clock::now();
    std::atomic<uint64_t> next_parent{first};
    std::atomic<uint64_t> drained{0};
    std::atomic<uint64_t> worker_sum_ns{0};
    auto work = [&] {
        const auto worker_begin = std::chrono::steady_clock::now();
        uint64_t local_drained = 0;
        for (;;) {
            const uint64_t local = next_parent.fetch_add(parent_step, std::memory_order_relaxed);
            if (local >= end) break;
            // Admission begins only when this task actually executes. A queued
            // task pins neither a global width freeze nor a historical layout.
            // Resolve the local parent anew: another level may have rebased
            // this level while the task waited in the pool or between parents.
            std::shared_lock<std::shared_mutex> freeze(width_freeze_);
            RcuReadGuard rcu;
            const Layout& lay = *rcu_dereference(layout_);
            MigrationState* current = MigrationForLevel(lay, level_idx);
            if (current != selected || lay.levels[level_idx].storage.get() != storage.get() ||
                current->background_drain_held.load(std::memory_order_acquire)) break;
            const uint64_t cidx = lay.levels[level_idx].baseChunk + local;
            // Background attempts skip busy parents/pairs AND saturated byte
            // credit. Neither condition can retain this global shared freeze.
            local_drained += MigrateLazyWidenParentWidthFrozen(
                lay, level_idx, cidx, /*demand=*/false);
        }
        drained.fetch_add(local_drained, std::memory_order_relaxed);
        worker_sum_ns.fetch_add(static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now() - worker_begin).count()),
            std::memory_order_relaxed);
    };
    const size_t tasks = std::max<size_t>(1, std::min<uint64_t>(
        configured_workers, (end - first) / parent_step));
    if (pipeline != nullptr && tasks > 1) {
        const auto batch = pipeline->CreateBatch();
        std::exception_ptr error;
        try {
            for (size_t task = 0; task < tasks; ++task) pipeline->Submit(batch, work);
        } catch (...) { error = std::current_exception(); }
        // Accepted tasks capture this stack, so even a partial submission
        // failure must join them before throwing. No shared freeze or RCU
        // section spans Submit/Wait; the old physical store alone is pinned.
        try { pipeline->Wait(batch); }
        catch (...) { if (!error) error = std::current_exception(); }
        if (error) std::rethrow_exception(error);
    } else work();

    uint64_t transient_peak = 0, transient_limit = 0, max_parent = 0, deferrals = 0;
    bool complete = false;
    {
        RcuReadGuard rcu;
        const Layout& lay = *rcu_dereference(layout_);
        const auto* current = MigrationForLevel(lay, level_idx);
        if (current == selected && lay.levels[level_idx].storage.get() == storage.get()) {
            transient_peak = current->transient_credit_peak.load(std::memory_order_relaxed);
            transient_limit = migration_credit_limit_.load(std::memory_order_relaxed);
            max_parent = current->transient_credit_max_parent.load(std::memory_order_relaxed);
            deferrals = current->transient_credit_deferrals.load(std::memory_order_relaxed);
            complete = current->flips.load(std::memory_order_acquire) == parent_count;
        }
    }
    // No wave-wide freeze is held here. Reclaiming one level cannot prevent
    // independent publication while its grace period waits on actual readers.
    (void)ReclaimCompletedMigrationSegments();
    if (complete) {
        std::unique_lock<std::shared_mutex> freeze(width_freeze_);
        std::lock_guard<std::mutex> writer(widen_mutex_);
        Layout* lay = layout_;
        MigrationState* current = MigrationForLevel(*lay, level_idx);
        if (current == selected && lay->levels[level_idx].storage.get() == storage.get() &&
            current->flips.load(std::memory_order_acquire) == current->old_num_chunks) {
            uint64_t tail = 0, tail_ns = 0;
            CompleteLazyWidenMigrationLocked(lay, level_idx, &tail, &tail_ns);
        }
    }
    lazy_widen_drain_max_parent_bytes_.store(max_parent, std::memory_order_relaxed);
    lazy_widen_drain_deferrals_.store(deferrals, std::memory_order_relaxed);
    if (PhaseTrace::Enabled() || complete) {
        const uint64_t elapsed = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now() - begin).count());
        LogDiagnostic(axiom::LogLevel::Info, "routing", [&](std::ostream& log) {
            log << "[trl-lazy-widen-drain] level=" << level_idx
                      << " worker_parents=" << drained.load(std::memory_order_relaxed)
                      << " workers=" << tasks << " tasks=" << tasks
                      << " transient-limit=" << transient_limit
                      << " transient-peak=" << transient_peak
                      << " transient-max-parent=" << max_parent
                      << " transient-deferrals=" << deferrals
                      << " worker_s=" << elapsed / 1e9
                      << " worker_sum_s=" << worker_sum_ns.load(std::memory_order_relaxed) / 1e9
                      << " completion_tail=0 completion_tail_s=0" << std::endl;
        });
    }
    return true;
}

bool TRLMap::SettleReleasedMigrationForSource(uint32_t level_idx) {
    std::shared_ptr<LevelStorage> storage;
    {
        RcuReadGuard rcu;
        const Layout& lay = *rcu_dereference(layout_);
        const auto* migration = MigrationForLevel(lay, level_idx);
        if (migration == nullptr || !migration->lazy_regeneration_widen) return true;
        if (migration->background_drain_held.load(std::memory_order_acquire)) return false;
        storage = lay.levels[level_idx].storage;
    }
    for (;;) {
        // Same-level drain ownership lasts one bounded wave, never the full
        // settlement and never another level's work. No RCU guard spans it.
        {
            std::unique_lock<std::mutex> drain(storage->migration_drain_mutex);
            (void)DrainLazyWidenMigrationUnlocked(level_idx, storage.get());
        }
        {
            RcuReadGuard rcu;
            const Layout& lay = *rcu_dereference(layout_);
            const auto* migration = MigrationForLevel(lay, level_idx);
            if (migration == nullptr || lay.levels[level_idx].storage.get() != storage.get())
                return true;
            if (migration->background_drain_held.load(std::memory_order_acquire)) return false;
        }
        // A busy same-level parent is a real settlement dependency. Relinquish
        // this caller's timeslice without reserving pool or publication locks.
        std::this_thread::yield();
    }
}

void TRLMap::MergeRepackNarrowedChunk(Layout& snap, MigrationState& mig,
                                      size_t level_index, uint64_t new_local_chunk) {
    const LevelState& old_lv = snap.levels[level_index];
    const LevelState& new_lv = mig.staging_levels[level_index];
    constexpr uint64_t S = kTrlSlotsPerChunk;

    // Two live sibling parents feed one staging child. Old slots 2s/2s+1 -> new
    // slot s, so the child's slots [0, S/2) come from parent oc0 and [S/2, S)
    // from oc1 (mirror of split's [0, half)->child0 / [half, S)->child1).
    const uint64_t oc0 = old_lv.baseChunk + 2 * new_local_chunk;
    const uint64_t oc1 = oc0 + 1;
    const uint64_t gc = new_lv.baseChunk + new_local_chunk;

    const uint8_t la_field_old = old_lv.cfg.lookaheadBits;
    const uint8_t la_field_new = new_lv.cfg.lookaheadBits;  // == la_field_old + 1
    const uint8_t vb = old_lv.cfg.valueBits;
    const uint32_t bpe_old = old_lv.bitsPerEntry;
    const uint32_t bpe_new = new_lv.bitsPerEntry;

    const uint32_t total_ec =
        ChunkAt(snap, oc0).elementCount + ChunkAt(snap, oc1).elementCount;
    if (total_ec == 0) return;  // child stays virgin (empty chunk)

    // Narrow drops nothing — every parent entry is re-slotted — so the child is
    // sized exactly at the sum of the two parents' counts, one allocation.
    LockStagingChunk(mig, gc);
    Chunk& child = StagingChunkForWrite(mig, gc);
    const size_t heap = HeapAllocationSize(total_ec, bpe_new);
    TrlStoreEntriesHandle(child, TrlEntriesAlloc(heap));
    if (child.entries_handle == 0) {
        UnlockStagingChunk(mig, gc);
        throw std::bad_alloc();
    }
    TrlChunkSetEntriesCapacity(child, heap);
    uint8_t* dst = PinEntries(child.entries_handle);
    std::memset(dst, 0, heap);

    // One linear walk of oc0 then oc1, appending in bitmap order. Because pairs
    // (2s, 2s+1) share a child slot and 2s (demote-bit 0) precedes 2s+1
    // (demote-bit 1) in ascending bit order, and child slot j = ((side*S)+bit)>>1
    // is monotonic non-decreasing across the whole walk, every child slot's
    // entries land contiguously — so we close each slot (set boundary + bitmap)
    // when the child slot index advances.
    uint32_t out_idx = 0;
    int64_t open_slot_j = -1;
    uint32_t open_last_out = 0;
    for (int side = 0; side < 2; ++side) {
        const uint64_t oc = (side == 0) ? oc0 : oc1;
        Chunk& parent = ChunkAt(snap, oc);
        const uint32_t ec = parent.elementCount;
        if (ec == 0) continue;
        EntriesPin parentPin(parent.entries_handle);
        const uint8_t* src = parentPin.ptr;
        if (src == nullptr) continue;

        uint32_t entry_idx = 0;
        for (uint64_t bit_off = 0; bit_off < S && entry_idx < ec; ++bit_off) {
            if ((parent.bitmap[bit_off / 8] & (1U << (bit_off % 8))) == 0) continue;
            const uint64_t child_j =
                ((static_cast<uint64_t>(side) * S) + bit_off) >> 1;
            const uint64_t demote_bit = bit_off & 1ULL;

            // Walk this parent slot's run.
            uint32_t run_end = entry_idx;
            while (run_end < ec) {
                const uint64_t cont = UnpackBits(src, static_cast<size_t>(run_end) * bpe_old, 1);
                run_end++;
                if (cont == 1) break;
            }
            for (uint32_t i = entry_idx; i < run_end; ++i) {
                const size_t ebo = static_cast<size_t>(i) * bpe_old;
                const uint64_t la = UnpackBits(src, ebo + 1, la_field_old);
                const uint64_t vl = UnpackBits(src, ebo + 1 + la_field_old, vb);
                const uint8_t w = old_lv.value_widths[static_cast<size_t>(vl)];
                // Demote the slot-parity bit into the lookahead at position w
                // (the new top valid bit); keep only the old valid low-w bits.
                const uint64_t la_valid = (w == 0) ? 0ULL : (la & ((1ULL << w) - 1ULL));
                const uint64_t new_la = la_valid | (demote_bit << w);

                const size_t off = static_cast<size_t>(out_idx) * bpe_new;
                if (la_field_new > 0) PackBits(dst, off + 1, new_la, la_field_new);
                PackBits(dst, off + 1 + la_field_new, vl, vb);

                if (static_cast<int64_t>(child_j) != open_slot_j) {
                    if (open_slot_j >= 0) {
                        const size_t bnd = static_cast<size_t>(open_last_out) * bpe_new;
                        PackBits(dst, bnd, 1, 1);
                        child.bitmap[static_cast<size_t>(open_slot_j) / 8] |=
                            static_cast<uint8_t>(1U << (static_cast<size_t>(open_slot_j) % 8));
                    }
                    open_slot_j = static_cast<int64_t>(child_j);
                }
                open_last_out = out_idx;
                out_idx++;
            }
            entry_idx = run_end;
        }
    }
    // Close the final open child slot.
    if (open_slot_j >= 0) {
        const size_t bnd = static_cast<size_t>(open_last_out) * bpe_new;
        PackBits(dst, bnd, 1, 1);
        child.bitmap[static_cast<size_t>(open_slot_j) / 8] |=
            static_cast<uint8_t>(1U << (static_cast<size_t>(open_slot_j) % 8));
    }

    // Conservation: both parents' entries land in the one child.
    {
        const uint32_t ec_sum = ChunkAt(snap, oc0).elementCount + ChunkAt(snap, oc1).elementCount;
        if (out_idx != ec_sum) {
            LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
                log << "[trlmap] FATAL narrow-merge dropped entries: parents=" << oc0
                          << "," << oc1 << " sum=" << ec_sum << " child=" << out_idx
                          << " level=" << level_index << std::endl;
            });
            std::abort();
        }
    }
    TrlStoreElementCount(child, out_idx);
    // Same coverage gap as widen-split: entry counts were checked, structure was not.
    if (!ValidateChunkLocked(child, bpe_new, "narrow-merge-child", gc, diagnostics_.context())) std::abort();
    ReleaseEntries(child.entries_handle);
    UnlockStagingChunk(mig, gc);
}

void TRLMap::ReLaRepackChunk(Layout& snap, MigrationState& mig,
                            size_t level_index, uint64_t cidx) {
    const LevelState& old_lv = snap.levels[level_index];
    const LevelState& new_lv = mig.staging_levels[level_index];
    Chunk& parent = ChunkAt(snap, cidx);
    const uint32_t ec = parent.elementCount;

    // Identity mapping: the child sits at the same chunk index, same slots, same
    // bitmap, same element count. Only the entry stream changes width.
    ChunkReadLock child_lock;
    child_lock.Lock(new_lv.storage->lock_bitmap, cidx - new_lv.baseChunk);
    Chunk& child = StagingChunkForWrite(mig, cidx);
    if (ec == 0) {
        child.bitmap = parent.bitmap;
        TrlStoreElementCount(child, 0);
        return;
    }

    const uint8_t la_old = old_lv.cfg.lookaheadBits;
    const uint8_t la_new = new_lv.cfg.lookaheadBits;
    // vb may CHANGE here, not just la. A tier's K_t re-grades upward as the tree deepens
    // (deepest=2 -> 4 -> 8), and valueBits mirrors K_t, so the value field widens. The
    // stored value is unchanged -- it is an index into the tier's id range and that range
    // is fixed at the cap -- only the field it occupies gets wider, so reading with
    // vb_old and writing with vb_new is the whole transformation. Narrowing vb is not
    // supported and never requested: K_t only rises.
    const uint8_t vb_old = old_lv.cfg.valueBits;
    const uint8_t vb_new = new_lv.cfg.valueBits;
    const uint32_t bpe_new = new_lv.bitsPerEntry;

    const size_t heap = HeapAllocationSize(ec, bpe_new);
    TrlStoreEntriesHandle(child, TrlEntriesAlloc(heap));
    if (child.entries_handle == 0) {
        throw std::bad_alloc();
    }
    TrlChunkSetEntriesCapacity(child, heap);
    struct UnpublishedChild {
        Chunk& chunk;
        bool complete = false;
        ~UnpublishedChild() {
            if (complete) return;
            TrlEntriesFree(chunk.entries_handle);
            TrlStoreEntriesHandle(chunk, 0);
            TrlChunkSetEntriesCapacity(chunk, 0);
            TrlStoreElementCount(chunk, 0);
            chunk.bitmap = {};
        }
    } unpublished{child};
    EntriesPin child_pin(child.entries_handle);
    uint8_t* dst = child_pin.ptr;
    std::memset(dst, 0, heap);

    EntriesPin parentPin(parent.entries_handle);
    const uint8_t* src = parentPin.ptr;
    if (src == nullptr) {
        // The old authority is still intact. Never publish an empty child for
        // a parent that promises entries; both stores remain owned on unwind.
        DiagnosticScope diagnostic_scope(diagnostics_.context());
        FailInvariant("trl-rela-parent-without-entries", io_retry_owner_);
    }

    detail::RepackRouteEntryWidths(src, dst, ec, la_old, la_new,
                                  vb_old, vb_new, old_lv.value_widths.data());

    child.bitmap = parent.bitmap;
    TrlStoreElementCount(child, ec);
    // Third migration path, same gap.
    if (!ValidateChunkLocked(child, bpe_new, "rela-repack-child", cidx, diagnostics_.context())) {
        DiagnosticScope diagnostic_scope(diagnostics_.context());
        FailInvariant("trl-rela-child-validation", io_retry_owner_);
    }
    unpublished.complete = true;
}

void TRLMap::RepackWidthMigrationChunks(Layout& snap, MigrationState& mig,
                                       size_t level_index) {
    const std::string trace_subject = "level-" + std::to_string(level_index);
    PhaseTrace trace(trace_subject);
    trace.Mark("trl.rela.begin");
    const auto started = std::chrono::steady_clock::now();
    const LevelState& old_level = snap.levels[level_index];
    const LevelState& new_level = mig.staging_levels[level_index];
    const uint64_t first = old_level.baseChunk;
    const uint64_t count = old_level.chunkCount;
    CompactionRoutePipeline* pipeline =
        migration_route_pipeline_.load(std::memory_order_acquire);
    // Identity mapping has no cross-parent dependency. Keep the existing
    // 16-segment reclamation envelope, with one owner per segment to avoid
    // cache-line sharing in the bitmap/authority arrays. Never queue these
    // jobs onto route workers: the caller holds their exclusive width lock.
    constexpr uint64_t kReclaimSegments = 16;
    const size_t workers = std::max<size_t>(1, std::min<uint64_t>(
        pipeline == nullptr ? 1 : pipeline->worker_count(),
        std::min<uint64_t>(kReclaimSegments,
                          (count + kChunksPerSeg - 1) / kChunksPerSeg)));
    const uint64_t population = level_packed_entry_counts_[level_index].load(
        std::memory_order_acquire);
    const uint64_t limit = std::max<uint64_t>(8ULL << 20,
        population / 8u + static_cast<uint64_t>((population & 7u) != 0));
    std::mutex admission_mutex;
    std::condition_variable admission_cv;
    uint64_t live = 0, peak = 0, largest_parent = 0;
    uint64_t tasks = 0;
    uint64_t admission_ns = 0, deferrals = 0, reclaim_ns = 0;
    std::atomic<uint64_t> worker_cpu_ns{0}, worker_wall_ns{0};
    std::atomic<int> first_error{0};
    IoRetryContext* const retry_context = io_retry_owner_
        ? io_retry_owner_ : current_io_retry_context;
    IoRetryJob* const retry_job = retry_context == current_io_retry_context
        ? current_io_retry_job : nullptr;
    const auto remember_failure = [&](int failure) {
        int expected = 0;
        first_error.compare_exchange_strong(expected, failure, std::memory_order_acq_rel);
        // Publish the terminal cause before waking retained admission. A bound
        // map never inherits a different database's ambient owner or job.
        if (retry_context) retry_context->BeginFailure(first_error.load(std::memory_order_acquire));
        {
            std::lock_guard<std::mutex> lock(admission_mutex);
            admission_cv.notify_all();
        }
    };
    auto cpu_now = [] {
        timespec time{};
        clock_gettime(CLOCK_THREAD_CPUTIME_ID, &time);
        return static_cast<uint64_t>(time.tv_sec) * 1000000000u + time.tv_nsec;
    };

    auto migrate = [&](uint64_t cidx) {
        LockLayoutChunk(snap, cidx);
        struct ParentLock {
            const Layout& layout;
            uint64_t index;
            bool held = true;
            ~ParentLock() { if (held) TRLMap::UnlockLayoutChunk(layout, index); }
            void Release() { TRLMap::UnlockLayoutChunk(layout, index); held = false; }
        } parent_lock{snap, cidx};
        Chunk* parent = LoadLayoutChunk(snap, cidx);
        // Reserve under the parent lock: ordinary point writers cannot grow
        // the source after its replacement allocation has been bounded.
        const uint64_t reserve = LazyWidenParentTransientUpperBound(
            parent == nullptr ? 0 : parent->elementCount,
            new_level.bitsPerEntry, 1);
        if (reserve == UINT64_MAX) std::abort();
        {
            const auto requested = std::chrono::steady_clock::now();
            std::unique_lock<std::mutex> lock(admission_mutex);
            // An individually oversized parent retains the old serial path's
            // one-parent allowance, but cannot overlap any other replacement.
            auto fits = [&] {
                return live == 0 || (reserve <= limit && live <= limit - reserve);
            };
            if (!fits()) ++deferrals;
            admission_cv.wait(lock, [&] { return first_error.load(std::memory_order_acquire) || fits(); });
            if (const int failure = first_error.load(std::memory_order_acquire))
                throw IoShutdownError(failure);
            admission_ns += static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now() - requested).count());
            live += reserve;
            peak = std::max(peak, live);
            largest_parent = std::max(largest_parent, reserve);
        }
        struct Credit {
            CompactionRoutePipeline* pipeline;
            std::mutex& mutex;
            std::condition_variable& changed;
            uint64_t& live;
            uint64_t bytes;
            ~Credit() {
                if (pipeline) pipeline->ReleaseRouteMemory(0, 0, bytes);
                {
                    std::lock_guard<std::mutex> lock(mutex);
                    if (live < bytes) std::abort();
                    live -= bytes;
                }
                changed.notify_all();
            }
        } credit{pipeline, admission_mutex, admission_cv, live, reserve};
        if (pipeline != nullptr) pipeline->AccountRouteMemory(0, 0, reserve);
        if (parent != nullptr) ReLaRepackChunk(snap, mig, level_index, cidx);
        // Identical publication/retirement ordering to the serial migration:
        // publish staging authority under the old lock, then free the source.
        RetireMigrationChunk(snap, &mig, cidx);
        mig.flips.fetch_add(1, std::memory_order_relaxed);
        if (parent != nullptr) {
            if (parent->entries_handle != 0) TrlEntriesFree(parent->entries_handle);
            TrlStoreEntriesHandle(*parent, 0);
            TrlChunkSetEntriesCapacity(*parent, 0);
            TrlStoreElementCount(*parent, 0);
            parent->bitmap = {};
        }
        parent_lock.Release();
        (void)CompleteMigrationChunkStorageRelease(snap, &mig, cidx);
    };

    for (uint64_t batch = 0; batch < count; batch += kReclaimSegments * kChunksPerSeg) {
        const uint64_t end = std::min(count, batch + kReclaimSegments * kChunksPerSeg);
        std::atomic<uint64_t> next_segment{batch};
        auto work = [&] {
            IoRetryScope retry_scope(retry_context, retry_job);
            const auto wall_begin = std::chrono::steady_clock::now();
            const uint64_t cpu_begin = cpu_now();
            try {
                for (;;) {
                    if (first_error.load(std::memory_order_acquire)) break;
                    const uint64_t segment = next_segment.fetch_add(
                        kChunksPerSeg, std::memory_order_relaxed);
                    if (segment >= end) break;
                    const uint64_t segment_end = std::min(end, segment + kChunksPerSeg);
                    for (uint64_t local = segment; local < segment_end; ++local) {
                        if (first_error.load(std::memory_order_acquire)) break;
                        migrate(first + local);
                    }
                }
            } catch (const IoShutdownError& failure) {
                remember_failure(failure.code().value());
            } catch (const std::bad_alloc&) {
                remember_failure(ENOMEM);
            } catch (...) {
                // Once source authority has moved, reverting the old snapshot
                // would discard migrated routes. Fail closed and let durable
                // database recovery rebuild; never publish a partial rollback.
                LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
                    axiom::DiagnosticPrintf(log, "[trlmap] FATAL width migration failed level=%zu\n", level_index);
                });
                std::abort();
            }
            worker_cpu_ns.fetch_add(cpu_now() - cpu_begin, std::memory_order_relaxed);
            worker_wall_ns.fetch_add(static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now() - wall_begin).count()),
                std::memory_order_relaxed);
        };
        std::array<std::thread, kReclaimSegments - 1> lanes;
        size_t created = 0;
        for (size_t lane = 1; lane < workers; ++lane) {
            try {
                lanes[created] = std::thread([&] {
                    DiagnosticScope diagnostic_scope(diagnostics_.context());
                    pthread_setname_np(pthread_self(), "axiom-rela");
                    work();
                });
                ++created;
            } catch (const std::system_error&) {
                // Thread creation is optional; existing lanes plus the caller
                // still consume the complete segment queue and join normally.
                break;
            } catch (const std::bad_alloc&) {
                // The optional lane's allocation was not accepted. Existing
                // lanes and the caller still own the complete work queue.
                break;
            }
        }
        tasks += created + 1;
        work();
        for (size_t lane = 0; lane < created; ++lane) lanes[lane].join();
        if (live != 0 || peak > std::max(limit, largest_parent)) std::abort();
        if (const int failure = first_error.load(std::memory_order_acquire)) {
            DiagnosticScope diagnostic_scope(diagnostics_.context());
            FailIoTerminal(retry_context && retry_context->error()
                ? retry_context->error() : failure, "trl-rela-allocation-or-terminal", retry_context);
        }
        // No migration worker holds a parent pointer past this join. Readers
        // retain the unchanged RCU grace-period protection during reclamation.
        const auto reclaim_begin = std::chrono::steady_clock::now();
        (void)ReclaimCompletedMigrationSegments();
        reclaim_ns += static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now() - reclaim_begin).count());
    }
    const double seconds = std::chrono::duration<double>(
        std::chrono::steady_clock::now() - started).count();
    LogDiagnostic(axiom::LogLevel::Info, "routing", [&](std::ostream& log) {
        axiom::DiagnosticPrintf(log,
            "[trl-rela-parallel] level=%zu entries=%llu chunks=%llu workers=%zu tasks=%llu "
            "transient-limit=%llu transient-peak=%llu transient-max-parent=%llu seconds=%.6f "
            "worker_cpu_s=%.6f worker_wall_s=%.6f admission_s=%.6f deferrals=%llu reclaim_s=%.6f\n",
            level_index, static_cast<unsigned long long>(population),
            static_cast<unsigned long long>(count), workers,
            static_cast<unsigned long long>(tasks), static_cast<unsigned long long>(limit),
            static_cast<unsigned long long>(peak), static_cast<unsigned long long>(largest_parent), seconds,
            worker_cpu_ns.load() / 1e9, worker_wall_ns.load() / 1e9, admission_ns / 1e9,
            static_cast<unsigned long long>(deferrals), reclaim_ns / 1e9);
    });
    trace.Mark("trl.rela.complete");
}

void TRLMap::NotifyBucketCreated(uint16_t value) {
    // Serialized with widening (and other notifies): layout_ transitions are
    // single-writer under widen_mutex_, so MigrationForLevel(*cur, li) is always null here.
    std::lock_guard<std::mutex> lock(widen_mutex_);
    Layout* cur = layout_;
    const uint32_t li = LevelForValue(cur->levels, value);
    if (MigrationForLevel(*cur, li) != nullptr && MigrationForLevel(*cur, li)->lazy_regeneration_widen &&
        MigrationForLevel(*cur, li)->modified_level == li) {
        // Staging metadata is immutable once published. The replacement run
        // may proceed at the successor's already-safe width; a later bucket
        // generation repays any remaining logical-width debt.
        return;
    }
    const LevelState& lv = cur->levels[li];
    if (value < lv.cfg.valueMin || value > lv.cfg.valueMax) return;
    const size_t idx = static_cast<size_t>(value - lv.cfg.valueMin);
    // Regeneration diagnostics, BEFORE the width early-return: the caller's
    // contract ("no live TRLMap entries carry `value`") holds either way, so
    // this is the reconciliation point for the entry-weight counter, and the
    // per-level replenish count is the debt-paydown rate DrainDiagString
    // reports as rgn=.
    if (value < kTrlMaxValueId) {
        // CONTRACT CHECK (was asserted, never verified): "no live TRLMap
        // entries carry `value`". Eager supersession lags removals past the
        // seal, widening any violation window. Loud line, replenish proceeds —
        // the counter is diagnostics-grade (removals may not decrement), so it
        // gates nothing until measured.
        const uint64_t live = value_entries_[value].load(std::memory_order_relaxed);
        if (live != 0) {
            struct timespec ts_nc{};
            clock_gettime(CLOCK_MONOTONIC, &ts_nc);
            LogDiagnostic(axiom::LogLevel::Info, "routing", [&](std::ostream& log) {
                axiom::DiagnosticPrintf(log,
                        "[replenish-contract] mono=%.3f value=%u level=%u live_entries=%llu\n",
                        ts_nc.tv_sec + ts_nc.tv_nsec / 1e9, (unsigned)value, li,
                        (unsigned long long)live);
            });
        }
        value_entries_[value].store(0, std::memory_order_relaxed);
    }
    if (li < replenish_count_.size())
        replenish_count_[li].fetch_add(1, std::memory_order_relaxed);
    const uint8_t full = lv.cfg.lookaheadBits;
    const uint32_t local = static_cast<uint32_t>(value - lv.cfg.valueMin);
    const uint64_t read_bit = local < 64 ? (uint64_t{1} << local) : 0;
    const bool was_suppressed =
        read_bit != 0 && (lv.cfg.read_suppressed_values & read_bit) != 0;
    if (lv.value_widths[idx] == full && !was_suppressed) return;
    if (const char* trace = std::getenv("AXIOM_LAYOUT_TRACE");
        trace != nullptr && trace[0] == '1') {
        struct timespec ts_rp{};
        clock_gettime(CLOCK_MONOTONIC, &ts_rp);
        LogDiagnostic(axiom::LogLevel::Info, "routing", [&](std::ostream& log) {
            axiom::DiagnosticPrintf(log, "[width-replenish] mono=%.3f value=%u level=%u w %u -> %u\n",
                    ts_rp.tv_sec + ts_rp.tv_nsec / 1e9, (unsigned)value, li,
                    (unsigned)lv.value_widths[idx], (unsigned)full);
        });
    }

    auto next = std::make_unique<Layout>();
    next->levels = cur->levels;  // copies value_widths with the rest
    next->num_chunks = cur->num_chunks;
    next->bit_space_size = cur->bit_space_size;

    next->levels[li].value_widths[idx] = full;
    next->levels[li].cfg.read_suppressed_values &= ~read_bit;

    Layout* published = next.release();
    rcu_assign_pointer(layout_, published);
    TrlSynchronizeRcu();
    delete cur;  // struct only — tables transferred to the successor
}

void TRLMap::NotifyBucketCreatedCapped(uint16_t value,
                                       uint32_t max_known_bits,
                                       bool count_replenishment) {
    std::lock_guard<std::mutex> lock(widen_mutex_);
    Layout* cur = layout_;
    const uint32_t li = LevelForValue(cur->levels, value);
    if (li >= cur->levels.size()) return;
    if (MigrationForLevel(*cur, li) != nullptr && MigrationForLevel(*cur, li)->lazy_regeneration_widen &&
        MigrationForLevel(*cur, li)->modified_level == li) return;
    const LevelState& lv = cur->levels[li];
    if (value < lv.cfg.valueMin || value > lv.cfg.valueMax) return;
    const size_t idx = static_cast<size_t>(value - lv.cfg.valueMin);
    const uint32_t bsp = lv.cfg.bitSpacePower;
    const uint8_t capped = static_cast<uint8_t>(std::min<uint32_t>(
        lv.cfg.lookaheadBits,
        max_known_bits > bsp ? max_known_bits - bsp : 0u));
    if (std::getenv("AXIOM_TRANSFER_TRACE") != nullptr) {
        LogDiagnostic(axiom::LogLevel::Info, "routing", [&](std::ostream& log) {
            log << "[transfer-width-birth] value=" << value
                      << " level=" << li << " bsp=" << bsp
                      << " field=" << static_cast<unsigned>(lv.cfg.lookaheadBits)
                      << " source_known=" << max_known_bits
                      << " old=" << static_cast<unsigned>(lv.value_widths[idx])
                      << " new=" << static_cast<unsigned>(capped) << std::endl;
        });
    }
    if (value < kTrlMaxValueId)
        value_entries_[value].store(0, std::memory_order_relaxed);
    if (count_replenishment && li < replenish_count_.size())
        replenish_count_[li].fetch_add(1, std::memory_order_relaxed);
    if (idx >= lv.value_widths.size()) return;
    const uint32_t local = static_cast<uint32_t>(value - lv.cfg.valueMin);
    const uint64_t read_bit = local < 64 ? (uint64_t{1} << local) : 0;
    const bool was_suppressed =
        read_bit != 0 && (lv.cfg.read_suppressed_values & read_bit) != 0;
    if (lv.value_widths[idx] == capped && !was_suppressed) return;
    auto next = std::make_unique<Layout>();
    next->levels = cur->levels;
    next->num_chunks = cur->num_chunks;
    next->bit_space_size = cur->bit_space_size;

    next->levels[li].value_widths[idx] = capped;
    next->levels[li].cfg.read_suppressed_values &= ~read_bit;
    Layout* published = next.release();
    rcu_assign_pointer(layout_, published);
    TrlSynchronizeRcu();
    delete cur;
}

bool TRLMap::BeginValueWidthRefresh(uint16_t value) {
    return BeginValueWidthRefreshGroup({value});
}

bool TRLMap::BeginValueWidthRefreshGroup(const std::vector<uint16_t>& values) {
    if (values.empty()) return false;
    std::unique_lock<std::shared_mutex> freeze(width_freeze_);
    std::lock_guard<std::mutex> lock(widen_mutex_);
    Layout* cur = layout_;
    const uint32_t li = LevelForValue(cur->levels, values.front());
    if (li >= cur->levels.size()) return false;
    if (MigrationForLevel(*cur, li) != nullptr) {
        if (!MigrationForLevel(*cur, li)->lazy_regeneration_widen) return false;
        if (MigrationForLevel(*cur, li)->modified_level == li) {
            if (!MigrationForLevel(*cur, li)->full_hash_regeneration) return false;
            const LevelState& staged = MigrationForLevel(*cur, li)->staging_levels[li];
            if (!staged.cfg.alt_width_active) return false;
            for (uint16_t value : values) {
                if (!staged.cfg.RefreshesValue(value)) return false;
            }
            return true;
        }
    }
    const LevelState& lv = cur->levels[li];
    if (lv.cfg.alt_width_active) return false;
    const uint8_t full_width = lv.cfg.lookaheadBits;
    uint8_t old_width = 0;
    bool width_initialized = false;
    bool multiple_members = false;
    for (uint16_t value : values) {
        if (LevelForValue(cur->levels, value) != li ||
            value < lv.cfg.valueMin || value > lv.cfg.valueMax) return false;
        const size_t vi = static_cast<size_t>(value - lv.cfg.valueMin);
        if (vi >= lv.value_widths.size() || lv.value_widths[vi] >= full_width)
            return false;
        if (!width_initialized) {
            old_width = lv.value_widths[vi];
            width_initialized = true;
        } else if (lv.value_widths[vi] != old_width) return false;
        multiple_members |= value != values.front();
    }
    std::shared_ptr<const LevelConfig::RefreshMembers> members;
    if (multiple_members) {
        auto group = std::make_shared<LevelConfig::RefreshMembers>();
        group->value_min = lv.cfg.valueMin;
        const size_t span = static_cast<size_t>(lv.cfg.valueMax - lv.cfg.valueMin) + 1u;
        group->bits.resize((span + 63u) / 64u, 0);
        for (uint16_t value : values) {
            const size_t local = static_cast<size_t>(value - group->value_min);
            group->bits[local / 64u] |= uint64_t{1} << (local % 64u);
        }
        members = std::move(group);
    }

    auto next = std::make_unique<Layout>();
    next->levels = cur->levels;
    next->num_chunks = cur->num_chunks;
    next->bit_space_size = cur->bit_space_size;
    // An unrelated lazy migration owns neither this level's encoding nor its
    // storage. Publish only this live refresh metadata, retaining its owner;
    // lazy completion adopts the latest live state for every other level.
    // This also repays capped recovery witnesses without a second namespace.

    // The registry names the completed encoding.  alt_width identifies only
    // the pre-epoch resident prefix.  New writes use the registry's full width
    // and append behind that prefix, preserving every run as [old][full].
    // RefreshRoutesByHashBatch consumes only the old resident population and
    // moves each refreshed entry to the full-width suffix.  Writing newcomers
    // at old width would create [old][full][old] after the first refresh and
    // make the generation boundary unknowable without per-entry state.
    next->levels[li].cfg.alt_width = old_width;
    next->levels[li].cfg.alt_width_active = true;
    next->levels[li].cfg.refresh_membership_valid = true;
    next->levels[li].cfg.refresh_value = values.front();
    next->levels[li].cfg.refresh_members = std::move(members);
    for (uint16_t value : values) {
        const size_t vi = static_cast<size_t>(value - lv.cfg.valueMin);
        next->levels[li].value_widths[vi] = full_width;
    }
    Layout* published = next.release();
    rcu_assign_pointer(layout_, published);
    TrlSynchronizeRcu();
    delete cur;
    return true;
}

bool TRLMap::ValueWidthRefreshActive(uint16_t value) const {
    RcuReadGuard rcu;
    const Layout& lay = *rcu_dereference(layout_);
    const uint32_t li = LevelForValue(lay.levels, value);
    if (li >= lay.levels.size()) return false;
    if (MigrationForLevel(lay, li) != nullptr && MigrationForLevel(lay, li)->lazy_regeneration_widen &&
        MigrationForLevel(lay, li)->full_hash_regeneration &&
        MigrationForLevel(lay, li)->modified_level == li) {
        return MigrationForLevel(lay, li)->staging_levels[li].cfg.RefreshesValue(value);
    }
    return lay.levels[li].cfg.RefreshesValue(value);
}

void TRLMap::FinishValueWidthRefresh(uint16_t value) {
    for (;;) {
        uint32_t pending_li = UINT32_MAX;
        {
            RcuReadGuard rcu;
            const Layout& lay = *rcu_dereference(layout_);
            const uint32_t li = LevelForValue(lay.levels, value);
            const auto* migration = MigrationForLevel(lay, li);
            if (li >= lay.levels.size()) return;
            const auto& config = migration != nullptr &&
                    migration->lazy_regeneration_widen &&
                    migration->modified_level == li
                ? migration->staging_levels[li].cfg : lay.levels[li].cfg;
            if (!config.RefreshesValue(value)) return;
            if (migration != nullptr && migration->lazy_regeneration_widen &&
                migration->full_hash_regeneration) pending_li = li;
        }
        if (pending_li != UINT32_MAX) {
            // The cold tail belongs to this level. Drain it through ordinary
            // bounded waves BEFORE entering exclusive metadata publication;
            // another level remains free to publish/settle throughout.
            if (!SettleReleasedMigrationForSource(pending_li)) {
                throw std::logic_error("TRLMap width refresh has an unreleased migration owner");
            }
        }
        std::unique_lock<std::shared_mutex> freeze(width_freeze_);
        std::lock_guard<std::mutex> lock(widen_mutex_);
        Layout* cur = layout_;
        const uint32_t li = LevelForValue(cur->levels, value);
        const auto* migration = MigrationForLevel(*cur, li);
        // Recheck after dropping the old snapshot. A new same-level epoch
        // cannot be cleared on the strength of a prior incarnation's drain.
        if (migration != nullptr && migration->lazy_regeneration_widen &&
            migration->full_hash_regeneration) continue;
        if (li >= cur->levels.size() ||
            !cur->levels[li].cfg.RefreshesValue(value)) return;

        auto next = std::make_unique<Layout>();
        next->levels = cur->levels;
        next->num_chunks = cur->num_chunks;
        next->bit_space_size = cur->bit_space_size;
        next->levels[li].cfg.alt_width = 0;
        next->levels[li].cfg.alt_width_active = false;
        next->levels[li].cfg.refresh_membership_valid = false;
        next->levels[li].cfg.refresh_value = 0;
        next->levels[li].cfg.refresh_members.reset();
        Layout* published = next.release();
        rcu_assign_pointer(layout_, published);
        TrlSynchronizeRcu();
        delete cur;
        return;
    }
}

bool TRLMap::EnsureLevelCapacity(uint32_t level_idx, uint64_t n_projected) {
    // RESHAPE BEFORE REASSIGN. A relabel keeps a generation's entries where they are, but
    // the level then has to hold the MERGED population -- roughly double. MEASURED failure
    // when this step was missing: level 5 sized bsp23 (8.39M slots) inherited 10.95M
    // entries, load factor 1.31, and the quotient filter's runs stopped terminating -- the
    // run burned 26% of a core with RSS flat and made zero progress for minutes. Capacity
    // is not an optimisation here, it is a precondition.
    // Bounded: each pass adds one bit, and bsp is capped well under 60.
    for (int guard = 0; guard < 24; ++guard) {
        uint8_t bsp = 0;
        {
            RcuReadGuard rcu;
            const Layout& lay = *rcu_dereference(layout_);
            if (level_idx >= lay.levels.size()) return false;
            bsp = lay.levels[level_idx].cfg.bitSpacePower;
        }
        if (bsp >= 60) return false;
        if (static_cast<double>(1ULL << bsp) * kMemoryOptimalMaxFill >=
            static_cast<double>(n_projected))
            return true;                       // already wide enough

        // NEVER DOWNSIZE, AND NEVER SPEND K.  One quotient widen promotes one
        // witnessed lookahead bit into the slot.  Width 1 -> 0 is still
        // K-neutral: the query gains exactly the slot bit it stops comparing
        // in the remainder.  The old `w < 2` guard incorrectly required a
        // permanent remainder bit and therefore coupled capacity to FPR
        // information, aborting a perfectly representable bsp==K layout.
        // Inspect LIVE packed entries, not dead registry values; generation
        // transfer deliberately leaves historical value widths behind.
        const uint32_t live_k = MinLiveKnownBits(level_idx);
        if (live_k == 0 || live_k <= bsp) return false;
        if (!WidenLevelBitspace(level_index_cast(level_idx), /*blocking=*/true))
            return false;
    }
    return false;
}

TRLMap::RegenerationCapacityResult
TRLMap::PrepareLevelCapacityForRegeneration(
    uint32_t level_idx, uint64_t n_projected, uint32_t desired_keff,
    uint32_t* established_keff) {
    if (established_keff != nullptr) *established_keff = 0;
    bool retried_after_refusal = false;
    for (int guard = 0; guard < 24; ++guard) {
        uint8_t bsp = 0, la = 0;
        bool pending_here = false;
        bool epoch_here = false;
        {
            RcuReadGuard rcu;
            const Layout& lay = *rcu_dereference(layout_);
            if (level_idx >= lay.levels.size())
                return RegenerationCapacityResult::kImpossible;
            const MigrationState* mig = MigrationForLevel(lay, level_idx);
            if (mig != nullptr &&
                (!mig->lazy_regeneration_widen ||
                 (mig->modified_level == level_idx &&
                  !mig->full_hash_regeneration))) {
                return RegenerationCapacityResult::kDeferred;
            }
            if (mig != nullptr && mig->modified_level == level_idx) {
                const LevelConfig& cfg = mig->staging_levels[level_idx].cfg;
                bsp = cfg.bitSpacePower;
                la = cfg.lookaheadBits;
                epoch_here = cfg.alt_width_active;
                pending_here = true;
            } else {
                const LevelConfig& cfg = lay.levels[level_idx].cfg;
                if (cfg.valueBits != 0 || cfg.valueMin != cfg.valueMax)
                    return mig != nullptr
                        ? RegenerationCapacityResult::kDeferred
                        : RegenerationCapacityResult::kImpossible;
                bsp = cfg.bitSpacePower;
                la = cfg.lookaheadBits;
                epoch_here = cfg.alt_width_active;
            }
        }
        const bool capacity_ready =
            static_cast<double>(uint64_t{1} << bsp) * kMemoryOptimalMaxFill >=
            static_cast<double>(n_projected);
        const bool contract_ready =
            desired_keff == 0 || static_cast<uint32_t>(bsp) + la >= desired_keff;
        // Completing the physical split does not complete its refresh epoch.
        // Both states retain the same immutable prepared K, even if a later
        // observation requests a higher or lower advisory target. Returning
        // that actual K also keeps SetLevelEffectiveK from reshaping the field
        // while old prefixes and refreshed suffixes coexist.
        const bool prepared_epoch = pending_here || epoch_here;
        if (capacity_ready && (contract_ready || prepared_epoch)) {
            if (established_keff != nullptr) {
                *established_keff = prepared_epoch
                    ? static_cast<uint32_t>(bsp) + la
                    : (desired_keff != 0
                           ? desired_keff
                           : static_cast<uint32_t>(bsp) + la);
            }
            return RegenerationCapacityResult::kReady;
        }
        // The caller must finish the current generation before preparing a
        // larger one. This defers only its level; no new namespace or capacity
        // is introduced while a mixed-width population remains live.
        if (prepared_epoch) return RegenerationCapacityResult::kDeferred;
        if (bsp >= 60)
            return RegenerationCapacityResult::kImpossible;

        uint32_t target_bsp = bsp;
        while (target_bsp < 60u &&
               static_cast<double>(uint64_t{1} << target_bsp) *
                       kMemoryOptimalMaxFill <
                   static_cast<double>(n_projected)) {
            ++target_bsp;
        }
        if (target_bsp >= 60u &&
            static_cast<double>(uint64_t{1} << target_bsp) *
                    kMemoryOptimalMaxFill <
                static_cast<double>(n_projected)) {
            return RegenerationCapacityResult::kImpossible;
        }
        // K-only debt still needs a regeneration epoch even when the resident
        // quotient table already has enough slots. Promoting one prefix bit
        // opens that epoch without allocating a shadow route population.
        if (target_bsp == bsp && !contract_ready) ++target_bsp;
        if (target_bsp <= bsp || target_bsp > 60u ||
            target_bsp - bsp > kMaxLazyWidenBitsPerMigration) {
            return RegenerationCapacityResult::kImpossible;
        }
        const uint32_t live_k = MinLiveKnownBits(level_idx);
        if (live_k == 0 || live_k < target_bsp)
            return RegenerationCapacityResult::kImpossible;
        if (!WidenLevelBitspace(level_index_cast(level_idx),
                                /*blocking=*/true,
                                /*lazy_regeneration_widen=*/true,
                                desired_keff,
                                /*full_hash_regeneration=*/true,
                                target_bsp)) {
            // A competing migration can win between the RCU observation and
            // the exclusive writer lock.  Re-observe once so that case is
            // reported as deferred rather than structurally impossible.
            if (!retried_after_refusal) {
                retried_after_refusal = true;
                continue;
            }
            return RegenerationCapacityResult::kImpossible;
        }
        retried_after_refusal = false;
    }
    return RegenerationCapacityResult::kImpossible;
}

bool TRLMap::EnsureLevelCapacityForRegeneration(
    uint32_t level_idx, uint64_t n_projected, uint32_t desired_keff) {
    return PrepareLevelCapacityForRegeneration(
               level_idx, n_projected, desired_keff, nullptr) ==
           RegenerationCapacityResult::kReady;
}

TRLMap::RegenerationCapacityResult
TRLMap::PrepareLevelForActiveIncoming(
    uint32_t level_idx, uint64_t active_population_bound,
    uint32_t desired_keff, uint64_t* drain_hold_token,
    std::optional<uint16_t> fresh_output_value) {
    if (drain_hold_token == nullptr)
        return RegenerationCapacityResult::kImpossible;
    *drain_hold_token = 0;
    active_population_bound = std::max<uint64_t>(1, active_population_bound);
    desired_keff = std::max<uint32_t>(1, desired_keff);
    if (desired_keff > 64u) return RegenerationCapacityResult::kImpossible;
    uint32_t target_bsp = 0;

    auto observe = [&]() -> RegenerationCapacityResult {
        target_bsp = 0;
        RcuReadGuard rcu;
        const Layout& lay = *rcu_dereference(layout_);
        if (level_idx >= lay.levels.size())
            return RegenerationCapacityResult::kImpossible;
        // A published lazy migration owns only its modified level (see the
        // successor composition in the lazy-widen completion). Another level
        // with enough capacity is independent work: NotifyBucketCreated has
        // already replenished the fresh value there, and its routes insert
        // under the live geometry exactly as flushes do during a migration.
        const bool staging_busy = MigrationForLevel(lay, level_idx) != nullptr;
        if (staging_busy && (!MigrationForLevel(lay, level_idx)->lazy_regeneration_widen ||
                             MigrationForLevel(lay, level_idx)->modified_level == level_idx)) {
            // The fresh output value must be replenished before its migration
            // snapshot is constructed. If somebody else already published a
            // snapshot, wait for it to commit and retry with a fresh output ID;
            // NotifyBucketCreated deliberately cannot mutate RCU-visible
            // staging metadata in place.
            return RegenerationCapacityResult::kDeferred;
        }
        const LevelState& level = lay.levels[level_idx];
        if (level.cfg.valueBits == 0 || level.cfg.valueMin == level.cfg.valueMax)
            return RegenerationCapacityResult::kImpossible;
        if (fresh_output_value &&
            (*fresh_output_value < level.cfg.valueMin ||
             *fresh_output_value > level.cfg.valueMax ||
             *fresh_output_value >= kTrlMaxValueId ||
             value_entries_[*fresh_output_value].load(std::memory_order_relaxed) != 0))
            return RegenerationCapacityResult::kImpossible;
        // The current global K describes new full-hash output, not the bits
        // retained by older runs. The unconstrained byte optimum may consume
        // a quotient bit that a live resident never stored. Restrict the cost
        // search rather than aborting or pretending zero padding is evidence.
        uint32_t promoted_budget = kMaxLazyWidenBitsPerMigration;
        for (size_t vi = 0; vi < level.value_widths.size(); ++vi) {
            const uint32_t value =
                static_cast<uint32_t>(level.cfg.valueMin) + vi;
            if (value < kTrlMaxValueId &&
                value_entries_[value].load(std::memory_order_relaxed) == 0) {
                continue;
            }
            promoted_budget = std::min<uint32_t>(
                promoted_budget, level.value_widths[vi]);
        }
        if (level.cfg.alt_width_active)
            promoted_budget = std::min<uint32_t>(
                promoted_budget, level.cfg.alt_width);
        target_bsp = std::max<uint32_t>(level.cfg.bitSpacePower,
            MemoryOptimalBitSpacePower(active_population_bound, desired_keff,
                level.cfg.bitSpacePower + promoted_budget));
        const uint32_t field_k = level.cfg.bitSpacePower + level.cfg.lookaheadBits;
        if (level.cfg.bitSpacePower >= target_bsp && field_k >= desired_keff)
            return RegenerationCapacityResult::kReady;
        // Required growth may publish a migration on this independent level.
        return RegenerationCapacityResult::kDeferred;
    };

    const RegenerationCapacityResult before = observe();
    if (before != RegenerationCapacityResult::kDeferred || target_bsp == 0)
        return before;

    // Compaction owns this preparation, but it must not queue an exclusive
    // width writer behind another route sweep: the scheduler drops the claim
    // and retries. A successful call publishes only the successor skeleton;
    // no route is copied until compaction touches its old parent.
    if (WidenLevelBitspace(level_index_cast(level_idx), /*blocking=*/false,
                           /*lazy_regeneration_widen=*/true,
                           desired_keff,
                           /*full_hash_regeneration=*/false,
                           target_bsp,
                           /*hold_background_drain=*/true,
                           fresh_output_value)) {
        {
            RcuReadGuard rcu;
            const Layout& lay = *rcu_dereference(layout_);
            if (MigrationForLevel(lay, level_idx) == nullptr || !MigrationForLevel(lay, level_idx)->lazy_regeneration_widen ||
                MigrationForLevel(lay, level_idx)->modified_level != level_idx ||
                !MigrationForLevel(lay, level_idx)->background_drain_held.load(
                    std::memory_order_acquire) ||
                MigrationForLevel(lay, level_idx)->ownership_epoch == 0) {
                std::abort();
            }
            *drain_hold_token = MigrationForLevel(lay, level_idx)->ownership_epoch;
        }
        LogDiagnostic(axiom::LogLevel::Info, "routing", [&](std::ostream& log) {
            log << "[trl-active-incoming] level=" << level_idx
                      << " bound=" << active_population_bound
                      << " k=" << desired_keff
                      << " target-bsp=" << target_bsp
                      << " owner=" << *drain_hold_token
                      << " fresh-value="
                      << (fresh_output_value ? int(*fresh_output_value) : -1)
                      << std::endl;
        });
        return RegenerationCapacityResult::kReady;
    }
    return observe();
}

bool TRLMap::ReleaseActiveIncomingMigration(
    uint32_t level_idx, uint64_t drain_hold_token) {
    if (drain_hold_token == 0) return true;
    RcuReadGuard rcu;
    Layout* lay = rcu_dereference(layout_);
    if (lay == nullptr || MigrationForLevel(*lay, level_idx) == nullptr ||
        !MigrationForLevel(*lay, level_idx)->lazy_regeneration_widen ||
        MigrationForLevel(*lay, level_idx)->full_hash_regeneration ||
        MigrationForLevel(*lay, level_idx)->modified_level != level_idx ||
        MigrationForLevel(*lay, level_idx)->ownership_epoch != drain_hold_token) {
        return false;
    }
    bool expected = true;
    return MigrationForLevel(*lay, level_idx)->background_drain_held.compare_exchange_strong(
        expected, false, std::memory_order_release,
        std::memory_order_relaxed);
}

size_t TRLMap::level_index_cast(uint32_t v) { return static_cast<size_t>(v); }

void TRLMap::BeginReplaceEpoch() {
    uint64_t num_chunks = 0;
    { RcuReadGuard rcu; num_chunks = rcu_dereference(layout_)->num_chunks; }
    const size_t words = static_cast<size_t>((num_chunks + 63u) / 64u);
    if (words > replace_claim_words_) {
        replace_claim_ = std::make_unique<std::atomic<uint64_t>[]>(words);
        replace_claim_words_ = words;
    }
    for (size_t i = 0; i < replace_claim_words_; ++i)
        replace_claim_[i].store(0, std::memory_order_relaxed);
}

bool TRLMap::ClaimChunkForReplace(uint64_t cidx) {
    const size_t w = static_cast<size_t>(cidx >> 6);
    if (replace_claim_ == nullptr || w >= replace_claim_words_) return false;
    const uint64_t bit = 1ULL << (cidx & 63u);
    return (replace_claim_[w].fetch_or(bit, std::memory_order_acq_rel) & bit) == 0;
}

bool TRLMap::WidenLevelBitspace(size_t level_index, bool blocking,
                                bool lazy_regeneration_widen,
                                uint32_t regeneration_keff_target,
                                bool full_hash_regeneration,
                                uint32_t quotient_bsp_target,
                                bool hold_background_drain,
                                std::optional<uint16_t> fresh_output_value) {
    // TRY, do not BLOCK. The route-flip sweep holds width_freeze_ SHARED for its
    // entire insert-then-remove span (load-bearing for read safety -- shortening
    // it caused measured route loss), and sweeps run 1.7-6.1s. Blocking here for
    // the EXCLUSIVE lock therefore waited seconds -- off-cpu measurement caught a
    // single 4826ms block in a 15s window -- and worse, std::shared_mutex gives
    // writers preference, so once this call queued, EVERY subsequent sweep blocked
    // behind it. One bit-reclamation operation serialized all of compaction, which
    // stops L0 ids freeing, backs up flushes and paces writers. That is the shape
    // of the weak throughput windows.
    //
    // Width changes are an optimization, not a correctness requirement, and the
    // governor re-polls every trlmap_widen_poll_ms. So take the lock only if it is
    // free and defer otherwise: no convoy, and the work still happens.
    // blocking=true is used by EnsureLevelCapacity, where the widen is a PRECONDITION for
    // an in-place generation flip rather than an optimisation -- deferring it there would
    // leave the level over capacity. Everything else keeps the try-lock behaviour above.
    std::unique_lock<std::shared_mutex> freeze =
        blocking ? std::unique_lock<std::shared_mutex>(width_freeze_)
                 : std::unique_lock<std::shared_mutex>(width_freeze_, std::try_to_lock);
    if (!freeze.owns_lock()) return false;   // a sweep holds it; retry on the next poll
    std::lock_guard<std::mutex> lock(widen_mutex_);

    // Single writer: layout_ transitions are serialized by widen_mutex_, and
    // this thread performs them, so plain reads of layout_ are safe here.
    Layout* cur = layout_;
    if (cur->levels.empty() || level_index >= cur->levels.size()) return false;
    if (published_source_retirement_refs_[level_index].load(
            std::memory_order_acquire) != 0) {
        return false;
    }
    if (MigrationForLevel(*cur, level_index) != nullptr) return false;
    // A mixed-width value has no per-entry generation tag. Split/repack may
    // use the uniform registry width only before that epoch begins. Preserve
    // its prepared quotient AND field until all members have been refreshed.
    if (cur->levels[level_index].cfg.alt_width_active) return false;
    if (full_hash_regeneration) {
        const LevelConfig& cfg = cur->levels[level_index].cfg;
        if (cfg.valueBits != 0 || cfg.valueMin != cfg.valueMax) return false;
    }
    if (fresh_output_value) {
        const LevelState& level = cur->levels[level_index];
        // Caller owns the unused run ID through the complete output stream.
        // Recheck under the layout-writer lock; never refresh a live resident
        // by simply changing its width metadata.
        if (!lazy_regeneration_widen || full_hash_regeneration ||
            *fresh_output_value < level.cfg.valueMin ||
            *fresh_output_value > level.cfg.valueMax ||
            *fresh_output_value >= kTrlMaxValueId ||
            value_entries_[*fresh_output_value].load(std::memory_order_relaxed) != 0)
            return false;
    }
    const uint32_t bsp_old = cur->levels[level_index].cfg.bitSpacePower;
    uint32_t bsp_new = bsp_old + 1u;
    if (lazy_regeneration_widen && quotient_bsp_target > bsp_new) {
        // One lazy migration may jump several quotient bits, but its per-parent
        // child metadata must remain a fixed bound. Larger governor moves are
        // completed as successive migrations after each one promotes.
        bsp_new = std::min<uint32_t>(
            std::min<uint32_t>(quotient_bsp_target, 60u),
            bsp_old + kMaxLazyWidenBitsPerMigration);
    }
    if (lazy_regeneration_widen && !full_hash_regeneration &&
        quotient_bsp_target != 0 && quotient_bsp_target <= bsp_old)
        bsp_new = bsp_old;  // Field-only K increase: no speculative quotient growth.
    if (bsp_new < bsp_old || bsp_new > 60u ||
        (bsp_new == bsp_old &&
         (!lazy_regeneration_widen || full_hash_regeneration))) return false;
    const uint32_t promoted_bits = bsp_new - bsp_old;

    // Regeneration-debt gate: widening promotes each entry's top VALID
    // lookahead bits into the slot index, so every live value in the level
    // must cover the complete jump. Compaction replenishment
    // (NotifyBucketCreated) is what re-enables widening once debt accumulates.
    {
        const LevelState& level = cur->levels[level_index];
        if (level.cfg.alt_width_active && level.cfg.alt_width < promoted_bits)
            return false;
        for (size_t vi = 0; vi < level.value_widths.size(); ++vi) {
            if (level.value_widths[vi] >= promoted_bits) continue;
            const uint32_t value =
                static_cast<uint32_t>(level.cfg.valueMin) + vi;
            // A dead value owns no packed information to promote. Its next
            // generation can start at the successor's full field width; only
            // values with resident routes constrain a quotient jump.
            if (value < kTrlMaxValueId &&
                value_entries_[value].load(std::memory_order_relaxed) == 0) {
                continue;
            }
            return false;
        }
    }

    std::vector<LevelConfig> new_cfgs;
    new_cfgs.reserve(cur->levels.size());
    for (size_t i = 0; i < cur->levels.size(); ++i) {
        new_cfgs.push_back(cur->levels[i].cfg);
    }
    new_cfgs[level_index].bitSpacePower = static_cast<uint8_t>(bsp_new);
    // Uniform output space: every level converges to K_target = max(bsp + la)
    // over live levels. A level at target sheds one field bit per widen (the
    // promoted bit leaves the stored lookahead anyway — the position is dead
    // weight); a level below target (K_target was raised by a deeper level's
    // creation) grows its field here, on its natural widen cadence. Existing
    // entries keep their registry widths either way — the field change only
    // resizes the slot they sit in (grown positions zero-padded; the compare
    // masks by per-value width).
    {
        uint32_t k_target = 0;
        for (const auto& lv : cur->levels) {
            k_target = std::max(k_target, static_cast<uint32_t>(lv.cfg.bitSpacePower) +
                                              static_cast<uint32_t>(lv.cfg.lookaheadBits));
        }
        if (regeneration_keff_target != 0) {
            k_target = std::max(k_target, regeneration_keff_target);
        }
        const uint32_t bsp_new = new_cfgs[level_index].bitSpacePower;
        uint32_t la_new = (k_target > bsp_new) ? (k_target - bsp_new) : 1u;
        la_new = std::max(1u, std::min({la_new, 64u - bsp_new, 56u}));
        new_cfgs[level_index].lookaheadBits = static_cast<uint8_t>(la_new);
    }
    if (bsp_new == bsp_old && new_cfgs[level_index].lookaheadBits <=
            cur->levels[level_index].cfg.lookaheadBits) return false;
    // The stolen slot bit is tracked by decrementing the widened level's
    // value_widths in the successor snapshot.

    RebuildLayoutForConfigs(new_cfgs, static_cast<int>(level_index),
                            /*narrowed_level=*/-1, /*relad_level=*/-1,
                            /*resized_empty_level=*/-1,
                            lazy_regeneration_widen,
                            full_hash_regeneration,
                            hold_background_drain, fresh_output_value);
    return true;
}

bool TRLMap::NarrowLevelBitspace(size_t level_index) {
    // TRY, do not BLOCK. The route-flip sweep holds width_freeze_ SHARED for its
    // entire insert-then-remove span (load-bearing for read safety -- shortening
    // it caused measured route loss), and sweeps run 1.7-6.1s. Blocking here for
    // the EXCLUSIVE lock therefore waited seconds -- off-cpu measurement caught a
    // single 4826ms block in a 15s window -- and worse, std::shared_mutex gives
    // writers preference, so once this call queued, EVERY subsequent sweep blocked
    // behind it. One bit-reclamation operation serialized all of compaction, which
    // stops L0 ids freeing, backs up flushes and paces writers. That is the shape
    // of the weak throughput windows.
    //
    // Width changes are an optimization, not a correctness requirement, and the
    // governor re-polls every trlmap_widen_poll_ms. So take the lock only if it is
    // free and defer otherwise: no convoy. Publish only metadata here; pair payloads migrate later
    // under shared width admission, so success cannot hold this lock for O(N).
    std::unique_lock<std::shared_mutex> freeze(width_freeze_, std::try_to_lock);
    if (!freeze.owns_lock()) return false;   // a sweep holds it; retry on the next poll
    std::lock_guard<std::mutex> lock(widen_mutex_);

    // Single writer (widen_mutex_ serializes all layout_ transitions).
    Layout* cur = layout_;
    if (cur->levels.empty() || level_index >= cur->levels.size()) return false;
    if (published_source_retirement_refs_[level_index].load(
            std::memory_order_acquire) != 0) {
        return false;
    }
    if (MigrationForLevel(*cur, level_index) != nullptr) return false;
    const LevelState& lv = cur->levels[level_index];
    if (lv.cfg.alt_width_active) return false;
    // Need >= 2 chunks to merge pairs, and the narrowed level must keep >= 1
    // chunk. Both hold exactly when chunkCount >= 2 (it is a power of two).
    if (lv.chunkCount < 2) return false;
    const uint32_t bsp_old = lv.cfg.bitSpacePower;
    const uint32_t la_old = lv.cfg.lookaheadBits;
    if (bsp_old <= 1) return false;
    // Narrow keeps output space K = bsp + la constant: bsp shrinks by one, the
    // demoted slot-parity bit becomes a lookahead bit (la grows by one). Respect
    // the physical lookahead-field ceiling; K is unchanged so the hash budget is
    // already satisfied (defensive check kept).
    const uint32_t la_new = la_old + 1u;
    if (la_new > 56u) return false;
    if ((bsp_old - 1u) + la_new > 64u) return false;

    std::vector<LevelConfig> new_cfgs;
    new_cfgs.reserve(cur->levels.size());
    for (const auto& l : cur->levels) new_cfgs.push_back(l.cfg);
    new_cfgs[level_index].bitSpacePower = static_cast<uint8_t>(bsp_old - 1u);
    new_cfgs[level_index].lookaheadBits = static_cast<uint8_t>(la_new);
    // The demoted slot bit is credited by incrementing this level's value_widths
    // in the successor snapshot (done inside RebuildLayoutForConfigs).

    RebuildLayoutForConfigs(new_cfgs, /*widened_level=*/-1,
                            static_cast<int>(level_index), /*relad_level=*/-1,
                            /*resized_empty_level=*/-1,
                            /*lazy_regeneration_widen=*/true);
    return true;
}

bool TRLMap::RelaLevelBitspace(size_t level_index, uint32_t la_new,
                              bool blocking) {
    // Governor rela is an optimization and is polled repeatedly. Never queue
    // its exclusive lock behind an active route sweep: std::shared_mutex is
    // writer-preferring here, so a queued writer prevents every later route
    // task from acquiring the shared freeze and turns one level's repack into
    // a map-wide convoy. Compaction-owned regeneration boundaries pass
    // blocking=true because their chosen K is a publication precondition.
    std::unique_lock<std::shared_mutex> freeze =
        blocking ? std::unique_lock<std::shared_mutex>(width_freeze_)
                 : std::unique_lock<std::shared_mutex>(width_freeze_,
                                                       std::try_to_lock);
    if (!freeze.owns_lock()) {
        governor_rela_deferrals_.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    std::lock_guard<std::mutex> lock(widen_mutex_);
    Layout* cur = layout_;
    if (cur->levels.empty() || level_index >= cur->levels.size()) return false;
    if (published_source_retirement_refs_[level_index].load(
            std::memory_order_acquire) != 0) {
        return false;
    }
    const LevelState& lv = cur->levels[level_index];
    const uint32_t bsp = lv.cfg.bitSpacePower;
    const uint32_t la_old = lv.cfg.lookaheadBits;
    // Clamp to the storable/physical box: field in [1,56], bsp+la <= 64.
    if (la_new < 1u) la_new = 1u;
    if (la_new > 56u) la_new = 56u;
    if (bsp + la_new > 64u) la_new = 64u - bsp;
    if (la_new == la_old) return false;
    // A different field would invalidate the current old/full boundary even
    // without changing slots. An unchanged-field request remains a no-op.
    if (lv.cfg.alt_width_active) return false;
    if (MigrationForLevel(*cur, level_index) != nullptr) return false;

    std::vector<LevelConfig> new_cfgs;
    new_cfgs.reserve(cur->levels.size());
    for (const auto& l : cur->levels) new_cfgs.push_back(l.cfg);
    new_cfgs[level_index].lookaheadBits = static_cast<uint8_t>(la_new);

    RebuildLayoutForConfigs(new_cfgs, /*widened_level=*/-1, /*narrowed_level=*/-1,
                            static_cast<int>(level_index));
    return true;
}

// Widen a level's VALUE field to `vb_new`, re-grading it to a larger K_t. Goes through
// the same relad (repack-width) migration as a lookahead change: bsp is untouched, the
// entry stream is rewritten at the new bitsPerEntry, and the stored value is copied
// through unchanged (it indexes the tier's id range, which is fixed at the cap).
//
// Called when a merge cascade creates a new deepest tier: every tier's distance from the
// bottom increases, so K_t rises and valueBits must follow or the tier's newly widened
// allocation window would produce ids the field cannot encode. A cascade empties every
// level it passes through, so in practice this repack copies few or no entries -- but it
// is correct either way rather than relying on the level being empty.
bool TRLMap::WidenLevelValueSpace(size_t level_index, uint32_t k_new) {
    std::unique_lock<std::shared_mutex> freeze(width_freeze_);
    std::lock_guard<std::mutex> lock(widen_mutex_);
    Layout* cur = layout_;
    if (cur->levels.empty() || level_index >= cur->levels.size()) return false;
    if (published_source_retirement_refs_[level_index].load(
            std::memory_order_acquire) != 0) {
        return false;
    }
    const LevelState& lv = cur->levels[level_index];
    const uint32_t span_old =
        static_cast<uint32_t>(lv.cfg.valueMax - lv.cfg.valueMin) + 1u;
    if (k_new <= span_old) return true;                 // already wide enough
    // The ROUTABLE span and the FIELD WIDTH must move together: valueBits has to be able
    // to name every value in [valueMin, valueMax], and the allocation window is what keeps
    // the two consistent (only the low K_t ids of the tier are ever handed out). Widening
    // one without the other is rejected by the layout validator -- which is what caught
    // this: a 1-bit field against an 8-value span failed AddLevel outright.
    uint32_t vb_new = 0;
    while ((1u << vb_new) < k_new) ++vb_new;
    if (vb_new < 1u) vb_new = 1u;
    if (vb_new > 16u) vb_new = 16u;               // value is a uint16 bucket id
    std::vector<LevelConfig> new_cfgs;
    new_cfgs.reserve(cur->levels.size());
    for (const auto& l : cur->levels) new_cfgs.push_back(l.cfg);
    new_cfgs[level_index].valueBits = static_cast<uint8_t>(vb_new);
    new_cfgs[level_index].valueMax =
        static_cast<uint16_t>(lv.cfg.valueMin + k_new - 1);
    const bool level_empty =
        level_index < level_packed_entry_counts_len_ &&
        level_packed_entry_counts_[level_index].load(
            std::memory_order_acquire) == 0;
    if (level_empty) {
        if (!PublishIndependentEmptyLevelMutationLocked(new_cfgs, level_index))
            return false;
    } else {
        if (MigrationForLevel(*cur, level_index) != nullptr) return false;
        RebuildLayoutForConfigs(new_cfgs, /*widened_level=*/-1,
                                /*narrowed_level=*/-1,
                                static_cast<int>(level_index));
    }
    // Keep the single layout-writer mutex through durable publication so log
    // order matches layout order, but release the map-wide sweep freeze first.
    // fsync latency is not a reason to convoy unrelated route-transfer work.
    freeze.unlock();
    if (!trlmap_dir_.empty()) AppendLayoutLogRecord();
    return true;
}

bool TRLMap::PublishIndependentEmptyLevelMutationLocked(
    const std::vector<LevelConfig>& new_cfgs, size_t level_index,
    EmptyLevelBirth* why) {
    auto refuse = [why](EmptyLevelBirth reason) {
        if (why != nullptr) *why = reason;
        return false;
    };
    Layout* cur = layout_;
    if (cur == nullptr || new_cfgs.size() != cur->levels.size() ||
        level_index >= cur->levels.size() ||
        level_index >= level_packed_entry_counts_len_ ||
        level_index >= kTrlMaxLevels) {
        return refuse(EmptyLevelBirth::kInvalid);
    }
    if (published_source_retirement_refs_[level_index].load(
            std::memory_order_acquire) != 0) {
        return refuse(EmptyLevelBirth::kRetirementRefs);
    }
    if (MigrationForLevel(*cur, level_index) != nullptr && MigrationForLevel(*cur, level_index)->modified_level == level_index)
        return refuse(EmptyLevelBirth::kMigrationBase);

    // Close the exact level's writer admission before trusting its zero count.
    // A writer either registered first (we defer) or cannot enter until the
    // new snapshot is visible.
    uint32_t expected_writers = 0;
    if (!level_writers_[level_index].compare_exchange_strong(
            expected_writers, kLevelWritersClosed,
            std::memory_order_acq_rel, std::memory_order_acquire)) {
        return refuse(EmptyLevelBirth::kWritersInFlight);
    }
    struct ReopenWriterGate {
        std::atomic<uint32_t>& slot;
        ~ReopenWriterGate() {
            const uint32_t old = slot.exchange(0, std::memory_order_release);
            if (old != kLevelWritersClosed) std::abort();
        }
    } reopen{level_writers_[level_index]};
    if (level_packed_entry_counts_[level_index].load(
            std::memory_order_acquire) != 0) {
        return refuse(EmptyLevelBirth::kNotEmpty);
    }

    // Counter zero is not allowed to hide stale route bytes. The changed level
    // is quiescent now, so validate every attached chunk before replacing or
    // reinterpreting its empty store.
    const LevelState& old_level = cur->levels[level_index];
    for (uint64_t local = 0; local < old_level.chunkCount; ++local) {
        Chunk* chunk = LoadLevelChunk(old_level, old_level.baseChunk + local);
        if (chunk == nullptr) {
            local = (((local >> kChunkSegLog2) + 1) << kChunkSegLog2) - 1;
            continue;
        }
        if (chunk->elementCount != 0 ||
            std::any_of(chunk->bitmap.begin(), chunk->bitmap.end(),
                        [](uint8_t byte) { return byte != 0; })) {
            LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
                axiom::DiagnosticPrintf(log,
                             "[trlmap] FATAL empty-level mutation found routes "
                             "level=%zu chunk=%llu entries=%u\n",
                             level_index,
                             static_cast<unsigned long long>(local),
                             chunk->elementCount);
            });
            std::abort();
        }
    }

    std::vector<LevelState> built;
    uint64_t bit_space_new = 0;
    BuildLevelStatesFromConfigs(new_cfgs, &built, &bit_space_new,
                                /*enforce_uniform_k=*/false);
    for (size_t li = 0; li < built.size(); ++li) {
        if (li == level_index) {
            if (built[li].chunkCount == cur->levels[li].chunkCount) {
                built[li].storage = cur->levels[li].storage;
            } else {
                built[li].storage = BuildLevelStorageOrThrow(
                    static_cast<size_t>(built[li].chunkCount));
            }
            // The builder supplies a fresh width registry for the next
            // generation of this proven-empty level.
        } else {
            built[li].storage = cur->levels[li].storage;
            built[li].migration = cur->levels[li].migration;
            built[li].value_widths = cur->levels[li].value_widths;
        }
    }

    auto next = std::make_unique<Layout>();
    next->levels = std::move(built);
    next->bit_space_size = bit_space_new;
    next->num_chunks = static_cast<size_t>(
        (bit_space_new + kTrlSlotsPerChunk - 1) / kTrlSlotsPerChunk);

    Layout* published = next.release();
    rcu_assign_pointer(layout_, published);
    TrlSynchronizeRcu();
    delete cur;
    g_layout_rebuilds.fetch_add(1, std::memory_order_relaxed);
    RecordTrlEvent(DebugFlightKind::kTrlLayoutCommit,
                   {static_cast<uint64_t>(level_index + 1),
                    published->levels.size(), 0,
                    published->levels[level_index].cfg.bitSpacePower,
                    published->levels[level_index].cfg.lookaheadBits,
                    published->levels[level_index].cfg.valueMin,
                    published->levels[level_index].cfg.valueMax});
    return true;
}

bool TRLMap::AddLevel(const LevelConfig& level) try {
    // An append changes no existing level's coordinates or physical store, so
    // it does not belong in the geometry migration namespace. Publish a new
    // immutable levels vector under the ordinary layout-writer mutex. If a
    // lazy migration is live, completion adopts this appended LevelState and
    // rebases it after the successor geometry. Existing route sweeps continue
    // on their old snapshot; no map-wide width freeze or migration wait is
    // required.
    std::lock_guard<std::mutex> lock(widen_mutex_);
    Layout* cur = layout_;
    if (cur->levels.empty()) return false;  // multi-level mode only
    if (cur->levels.size() >= kTrlMaxLevels) return false;  // counter-array capacity
    const LevelConfig& last = cur->levels.back().cfg;
    // ASCENDING AND NON-OVERLAPPING, not strictly contiguous. A level's routable span is
    // its tier's CURRENT K_t, while the allocator reserves the tier a full cap-sized id
    // range so that K_t can re-grade upward (2 -> 4 -> 8) without any id moving. That
    // leaves a gap between one level's valueMax and the next level's valueMin, covering
    // ids the tier cannot yet name and which the allocation window therefore never hands
    // out. LevelForValue is a linear scan over explicit [valueMin, valueMax] ranges, so a
    // gap is unreachable rather than misrouted; requiring exact contiguity would force
    // spans to equal the reserved ranges, which is what makes graded valueBits impossible.
    if (level.valueMin <= last.valueMax) return false;
    if (level.valueMax < level.valueMin) return false;
    if (level.bitSpacePower == 0 || level.lookaheadBits == 0) return false;
    // Arch v2 4f: a SINGLE-VALUE level (growing bottom) legitimately has a
    // 0-bit value field -- the value is the level's sole id (cfg.valueMin ==
    // cfg.valueMax), reconstructed by every decode as valueMin + Unpack(0).
    // Multi-value levels still require a field wide enough for their range
    // (checked below and in BuildLevelStatesFromConfigs' derive path).
    if (level.valueBits == 0 && level.valueMin != level.valueMax) return false;
    const uint32_t range = static_cast<uint32_t>(level.valueMax - level.valueMin) + 1u;
    if (level.valueBits < 16 && range > (1u << level.valueBits)) return false;

    std::vector<LevelConfig> new_cfgs;
    new_cfgs.reserve(cur->levels.size() + 1);
    for (const auto& lv : cur->levels) new_cfgs.push_back(lv.cfg);
    new_cfgs.push_back(level);

    std::vector<LevelState> built;
    uint64_t bit_space_new = 0;
    BuildLevelStatesFromConfigs(new_cfgs, &built, &bit_space_new,
                                /*enforce_uniform_k=*/false);
    LevelState appended = std::move(built.back());
    appended.storage = BuildLevelStorageOrThrow(
        static_cast<size_t>(appended.chunkCount));

    auto next = std::make_unique<Layout>();
    next->levels = cur->levels;
    next->levels.push_back(std::move(appended));
    next->bit_space_size = bit_space_new;
    next->num_chunks = static_cast<size_t>(
        (bit_space_new + kTrlSlotsPerChunk - 1) / kTrlSlotsPerChunk);

    // All successor allocations are complete. Its exact record becomes
    // durable before readers or allocator callers can observe the new range.
    // A failed barrier may still leave a valid durable-ahead record; retain
    // the old runtime image and let reopen reconstruct that authority.
    if (!trlmap_dir_.empty()) AppendLayoutLogRecord(next.get());
    Layout* published = next.release();
    multi_level_enabled_.store(true, std::memory_order_release);
    // Only the new, validated level's explicit initial bits are seeded. Do
    // not reapply stale config masks from existing levels during a rebuild,
    // or clear a lifetime fence installed before this level was appended.
    SeedValueReadSuppression(level);
    rcu_assign_pointer(layout_, published);
    TrlSynchronizeRcu();
    delete cur;

    const size_t appended_index = published->levels.size() - 1;
    if (appended_index >= kTrlMaxLevels) std::abort();
    level_packed_entry_counts_[appended_index].store(
        0, std::memory_order_relaxed);
    level_packed_entry_counts_len_.store(published->levels.size(),
                                         std::memory_order_release);
    g_layout_rebuilds.fetch_add(1, std::memory_order_relaxed);

    RecordTrlEvent(DebugFlightKind::kTrlLevelBirth,
                   {new_cfgs.size() - 1, level.bitSpacePower,
                    level.lookaheadBits, level.valueMin, level.valueMax});
    return true;
} catch (const std::bad_alloc&) {
    // The successor is still locally owned at every allocating operation;
    // none of those refusals may expose a partially prepared level.
    FailIoTerminal(ENOMEM, "trl-layout-successor-allocation", io_retry_owner_);
}

// ─── Arch v2 4e: level ping-pong reset ──────────────────────────────────────
// A merge consumes its ENTIRE source tier, so removal is a level-granular
// fact: ResetLevelSlot empties every chunk of the slot under its lock
// (O(chunks), no per-entry decode -- the same free-under-lock protocol every
// rebuild already uses), and ReleaseLevelSegments detaches the emptied
// slot's storage so a dormant spare costs nothing. ActivateLevelSegments
// re-attaches storage before the slot accepts its next generation. All
// three serialize with layout writers via widen_mutex_, so no migration can
// interleave. Readers are safe throughout: Get takes the chunk lock before
// scanning, skips levels whose entry count is zero, and tolerates a null
// segment (released spare) by treating it as empty.

bool TRLMap::ResizeEmptyLevel(uint32_t level_idx, uint8_t bsp, uint8_t la) {
    // Same locking discipline as WidenLevelBitspace: never block behind a
    // sweep's shared freeze -- the caller (merge scheduler) retries next pass.
    std::unique_lock<std::shared_mutex> freeze(width_freeze_, std::try_to_lock);
    if (!freeze.owns_lock()) return false;
    std::lock_guard<std::mutex> lock(widen_mutex_);
    Layout* cur = layout_;
    if (cur->levels.empty() || level_idx >= cur->levels.size()) return false;
    if (published_source_retirement_refs_[level_idx].load(
            std::memory_order_acquire) != 0) {
        return false;
    }
    if (level_idx < level_packed_entry_counts_len_ &&
        level_packed_entry_counts_[level_idx].load(std::memory_order_acquire) != 0)
        return true;   // not empty: geometry is the governor's business
    // STRUCTURAL emptiness, not advisory. The packed-entry counter is added
    // AFTER a writer emits its bytes (:5264, :6779), so counter==0 admits an
    // in-flight batch whose stream is already in the chunks. Resizing then
    // changes bitsPerEntry with NO repack (resized_empty skips it by design) —
    // the written stream keeps the old stride, the level reads with the new
    // one, and every index>=1 entry's lookahead is displaced by the stride
    // delta: the PROVEN corruption behind the supersession gate misses (all 7
    // era-solver samples = correct K=27-era bits displaced +2). A registered
    // writer means bytes may exist that the counter cannot see yet: refuse and
    // let the caller retry next pass (its documented control flow).
    if (level_idx < kTrlMaxLevels &&
        level_writers_[level_idx].load(std::memory_order_acquire) != 0) {
        struct timespec ts_rz{};
        clock_gettime(CLOCK_MONOTONIC, &ts_rz);
        LogDiagnostic(axiom::LogLevel::Info, "routing", [&](std::ostream& log) {
            axiom::DiagnosticPrintf(log,
                    "[resize-refused] mono=%.3f level=%u writers in flight\n",
                    ts_rz.tv_sec + ts_rz.tv_nsec / 1e9, level_idx);
        });
        return false;
    }
    const LevelConfig& c = cur->levels[level_idx].cfg;
    if (c.bitSpacePower == bsp && c.lookaheadBits == la) return true;  // already there
    std::vector<LevelConfig> new_cfgs;
    new_cfgs.reserve(cur->levels.size());
    for (const auto& lv : cur->levels) new_cfgs.push_back(lv.cfg);
    new_cfgs[level_idx].bitSpacePower = bsp;
    new_cfgs[level_idx].lookaheadBits = la;
    return PublishIndependentEmptyLevelMutationLocked(new_cfgs, level_idx);
}

const char* TRLMap::EmptyLevelBirthName(EmptyLevelBirth r) {
    switch (r) {
        case EmptyLevelBirth::kNotEmpty: return "not-empty";
        case EmptyLevelBirth::kAlreadyThere: return "already-there";
        case EmptyLevelBirth::kResized: return "resized";
        case EmptyLevelBirth::kEncodingOnly: return "encoding-only";
        case EmptyLevelBirth::kFreezeBusy: return "freeze-busy";
        case EmptyLevelBirth::kMigrationBase: return "migration-base";
        case EmptyLevelBirth::kWritersInFlight: return "writers-in-flight";
        case EmptyLevelBirth::kRetirementRefs: return "retirement-refs";
        case EmptyLevelBirth::kInvalid: return "invalid";
    }
    return "unknown";
}

uint64_t TRLMap::StagingMigrationOwner() const {
    RcuReadGuard rcu;
    const Layout& lay = *rcu_dereference(layout_);
    uint64_t oldest = 0;
    for (const auto& level : lay.levels) {
        const auto* migration = level.migration;
        if (migration != nullptr && migration->ownership_epoch != 0 &&
            (oldest == 0 || migration->ownership_epoch < oldest))
            oldest = migration->ownership_epoch;
    }
    return oldest;
}

uint64_t TRLMap::StagingMigrationOwner(uint32_t level_idx) const {
    RcuReadGuard rcu;
    const auto* migration = MigrationForLevel(*rcu_dereference(layout_), level_idx);
    return migration != nullptr ? migration->ownership_epoch : 0;
}

TRLMap::EmptyLevelBirth TRLMap::BirthEmptyLevel(uint32_t level_idx,
                                                 uint8_t bsp, uint8_t la,
                                                 bool wait_for_shared_freeze) {
    if (la == 0 || bsp == 0) return EmptyLevelBirth::kInvalid;
    const uint32_t keff = uint32_t{bsp} + uint32_t{la};

    // 1. Answer the no-op cases from the published snapshot. Nothing is
    //    mutated on these paths, so neither freeze mode nor widen_mutex_ is
    //    needed; the exclusive try below would only park a birth behind
    //    unrelated sweeps to learn that there is nothing to do.
    uint8_t seen_bsp = 0;
    {
        RcuReadGuard rcu;
        const Layout& lay = *rcu_dereference(layout_);
        if (lay.levels.empty() || level_idx >= lay.levels.size() ||
            level_idx >= kTrlMaxLevels) {
            return EmptyLevelBirth::kInvalid;
        }
        if (published_source_retirement_refs_[level_idx].load(
                std::memory_order_acquire) != 0) {
            return EmptyLevelBirth::kRetirementRefs;
        }
        if (level_idx < level_packed_entry_counts_len_ &&
            level_packed_entry_counts_[level_idx].load(
                std::memory_order_acquire) != 0) {
            return EmptyLevelBirth::kNotEmpty;
        }
        const LevelConfig& c = lay.levels[level_idx].cfg;
        if (c.bitSpacePower == bsp && c.lookaheadBits == la)
            return EmptyLevelBirth::kAlreadyThere;
        seen_bsp = c.bitSpacePower;
    }

    // 2. One exclusive attempt: identical discipline to ResizeEmptyLevel.
    EmptyLevelBirth why = EmptyLevelBirth::kFreezeBusy;
    {
        std::unique_lock<std::shared_mutex> freeze(width_freeze_,
                                                   std::try_to_lock);
        if (freeze.owns_lock()) {
            std::lock_guard<std::mutex> lock(widen_mutex_);
            Layout* cur = layout_;
            if (cur->levels.empty() || level_idx >= cur->levels.size())
                return EmptyLevelBirth::kInvalid;
            if (published_source_retirement_refs_[level_idx].load(
                    std::memory_order_acquire) != 0) {
                return EmptyLevelBirth::kRetirementRefs;
            }
            if (level_idx < level_packed_entry_counts_len_ &&
                level_packed_entry_counts_[level_idx].load(
                    std::memory_order_acquire) != 0) {
                return EmptyLevelBirth::kNotEmpty;
            }
            const LevelConfig& c = cur->levels[level_idx].cfg;
            if (c.bitSpacePower == bsp && c.lookaheadBits == la)
                return EmptyLevelBirth::kAlreadyThere;
            seen_bsp = c.bitSpacePower;
            if (level_writers_[level_idx].load(std::memory_order_acquire) != 0) {
                // See ResizeEmptyLevel: bytes may exist that the counter
                // cannot see yet. Never reinterpret them under a new stride.
                why = EmptyLevelBirth::kWritersInFlight;
            } else {
                std::vector<LevelConfig> new_cfgs;
                new_cfgs.reserve(cur->levels.size());
                for (const auto& lv : cur->levels) new_cfgs.push_back(lv.cfg);
                new_cfgs[level_idx].bitSpacePower = bsp;
                new_cfgs[level_idx].lookaheadBits = la;
                if (PublishIndependentEmptyLevelMutationLocked(
                        new_cfgs, level_idx, &why)) {
                    return EmptyLevelBirth::kResized;
                }
            }
        }
    }
    // Only an unavailable freeze or a base-moving conflict with another
    // level's migration is answered by the encoding-only birth. A registered
    // writer, a pending retirement, or an undersized slot keep the caller's
    // retry semantics: the first two are transient, the last needs capacity
    // that only the exclusive resize can add.
    if (why != EmptyLevelBirth::kFreezeBusy &&
        why != EmptyLevelBirth::kMigrationBase) {
        return why;
    }
    if (seen_bsp < bsp) return why;

    // 3. Encoding-only birth under the shared freeze. The slot count is kept,
    //    so every level's baseSlot/baseChunk is unchanged and an in-flight
    //    migration's old-parent namespace does not move. The level is proven
    //    empty and its writer admission is closed by the publish primitive;
    //    route sweeps never address an empty level, and readers/sweeps hold
    //    RCU read sections around every layout dereference, so replacing the
    //    Layout object here is the same operation AddLevel already performs
    //    without any freeze.
    {
        std::shared_lock<std::shared_mutex> freeze(width_freeze_, std::defer_lock);
        if (wait_for_shared_freeze) freeze.lock();
        else if (!freeze.try_lock()) return EmptyLevelBirth::kFreezeBusy;
        std::lock_guard<std::mutex> lock(widen_mutex_);
        Layout* cur = layout_;
        if (cur->levels.empty() || level_idx >= cur->levels.size())
            return EmptyLevelBirth::kInvalid;
        if (published_source_retirement_refs_[level_idx].load(
                std::memory_order_acquire) != 0) {
            return EmptyLevelBirth::kRetirementRefs;
        }
        if (level_idx < level_packed_entry_counts_len_ &&
            level_packed_entry_counts_[level_idx].load(
                std::memory_order_acquire) != 0) {
            return EmptyLevelBirth::kNotEmpty;
        }
        const LevelConfig& c = cur->levels[level_idx].cfg;
        if (c.bitSpacePower < bsp) return why;  // shrank underneath: retry
        const uint8_t la_keep = static_cast<uint8_t>(std::clamp<uint32_t>(
            keff > c.bitSpacePower ? keff - c.bitSpacePower : 1u, 1u, 56u));
        if (c.lookaheadBits == la_keep) return EmptyLevelBirth::kAlreadyThere;
        if (level_writers_[level_idx].load(std::memory_order_acquire) != 0)
            return EmptyLevelBirth::kWritersInFlight;
        std::vector<LevelConfig> new_cfgs;
        new_cfgs.reserve(cur->levels.size());
        for (const auto& lv : cur->levels) new_cfgs.push_back(lv.cfg);
        new_cfgs[level_idx].lookaheadBits = la_keep;
        EmptyLevelBirth shared_why = EmptyLevelBirth::kInvalid;
        if (PublishIndependentEmptyLevelMutationLocked(new_cfgs, level_idx,
                                                       &shared_why)) {
            return EmptyLevelBirth::kEncodingOnly;
        }
        // With an unchanged slot count no base moves, so a refusal here is a
        // transient writer/retirement condition (or nonempty), never the
        // migration conflict the exclusive attempt saw.
        return shared_why;
    }
}

bool TRLMap::ActivateLevelSegments(uint32_t level_idx) {
    // With lazy segments there is nothing to pre-attach: every write site materialises its
    // own segment. Eagerly attaching here would re-create the exact waste this change
    // removes -- a freshly flipped spare would be born at full width holding no routes.
    // Kept as a successful no-op so the callers' "activation failed, retry next pass"
    // control flow is untouched.
    if (LazySegmentsEnabled()) return true;
    std::lock_guard<std::mutex> lock(widen_mutex_);
    Layout* cur = layout_;
    if (level_idx >= cur->levels.size()) return false;
    if (published_source_retirement_refs_[level_idx].load(
            std::memory_order_acquire) != 0) {
        return false;
    }
    const LevelState& st = cur->levels[level_idx];
    for (uint64_t local = 0; local < st.chunkCount;) {
        const uint64_t s = local >> kChunkSegLog2;
        if (LoadChunkSegment(st.storage->chunk_segs, s) == nullptr) {
            Chunk* seg = AllocChunkSegment();
            if (seg == nullptr) return false;
            StoreChunkSegment(st.storage->chunk_segs, s, seg);
        }
        local = (s + 1) << kChunkSegLog2;
    }
    return true;
}

// Shared precondition test. `levels` is the candidate level vector; sibling_out receives the
// index that currently owns new_value (-1 = nobody). Pure, no locks -- callers hold what
// they need.
bool TRLMap::RelabelPreconditionsOk(const std::vector<TRLMap::LevelState>& levels,
                                    uint32_t level_idx, uint16_t new_value,
                                    const std::atomic<uint64_t>* packed_counts,
                                    size_t packed_len,
                                    const std::atomic<uint32_t>* writers,
                                    int* sibling_out) {
    *sibling_out = -1;
    if (level_idx >= levels.size()) return false;
    const auto& c = levels[level_idx].cfg;
    if (c.valueBits != 0 || c.valueMin != c.valueMax) return false;
    if (new_value >= kTrlMaxValueId) return false;
    if (new_value == c.valueMin) return true;

    int sibling = -1;
    for (uint32_t i = 0; i < static_cast<uint32_t>(levels.size()); ++i) {
        if (i == level_idx) continue;
        const auto& o = levels[i].cfg;
        if (new_value >= o.valueMin && new_value <= o.valueMax) { sibling = static_cast<int>(i); break; }
    }
    if (sibling >= 0) {
        const size_t si = static_cast<size_t>(sibling);
        const auto& o = levels[si].cfg;
        if (o.valueBits != 0 || o.valueMin != o.valueMax) return false;
        if (si < packed_len && packed_counts[si].load(std::memory_order_acquire) != 0) return false;
        if (si < kTrlMaxLevels && writers[si].load(std::memory_order_acquire) != 0) return false;
    }

    // NON-OVERLAP TEST on the post-swap assignment. Ordering by level index is deliberately
    // NOT required (see BuildLevelStatesFromConfigs): a swap of two adjacent ids is always
    // descending, so demanding ascending order would make the flip inexpressible. What must
    // hold is that no id is claimed twice, or LevelForValue's scan resolves by scan order.
    std::vector<uint32_t> vals;
    vals.reserve(levels.size());
    for (uint32_t i = 0; i < static_cast<uint32_t>(levels.size()); ++i) {
        if (i == level_idx) vals.push_back(new_value);
        else if (sibling >= 0 && i == static_cast<uint32_t>(sibling))
            vals.push_back(levels[level_idx].cfg.valueMin);   // takes the retired id
        else vals.push_back(levels[i].cfg.valueMax);
    }
    for (size_t i = 0; i < vals.size(); ++i)
        for (size_t j = i + 1; j < vals.size(); ++j)
            if (vals[i] == vals[j]) return false;

    *sibling_out = sibling;
    return true;
}

bool TRLMap::CanRelabelLevelValue(uint32_t level_idx, uint16_t new_value) const {
    RcuReadGuard rcu;
    const Layout& lay = *rcu_dereference(layout_);
    if (level_idx < published_source_retirement_refs_.size() &&
        published_source_retirement_refs_[level_idx].load(
            std::memory_order_acquire) != 0) {
        return false;
    }
    int sib = -1;
    return RelabelPreconditionsOk(lay.levels, level_idx, new_value,
                                  level_packed_entry_counts_.get(),
                                  level_packed_entry_counts_len_,
                                  level_writers_, &sib);
}

// Publish a levels-vector mutation with no table changes (same shape as NotifyBucketCreated:
// chunk table, lock bitmap and every entry buffer are SHARED with the current layout).
void TRLMap::PublishLevelMutation(const std::function<void(std::vector<LevelState>&)>& fn) {
    std::lock_guard<std::mutex> lock(widen_mutex_);
    Layout* cur = layout_;
    auto next = std::make_unique<Layout>();
    next->levels = cur->levels;
    next->num_chunks = cur->num_chunks;
    next->bit_space_size = cur->bit_space_size;

    fn(next->levels);
    Layout* published = next.release();
    rcu_assign_pointer(layout_, published);
    TrlSynchronizeRcu();
    delete cur;
}

bool TRLMap::RelabelLevelValue(uint32_t level_idx, uint16_t new_value) {
    // Same lock order as AddLevel: width_freeze_ (no width change mid-sweep) then
    // widen_mutex_ (single layout writer).
    std::unique_lock<std::shared_mutex> freeze(width_freeze_);
    std::lock_guard<std::mutex> lock(widen_mutex_);
    Layout* cur = layout_;
    if (level_idx >= cur->levels.size()) return false;
    if (published_source_retirement_refs_[level_idx].load(
            std::memory_order_acquire) != 0) {
        return false;
    }
    if (MigrationForLevel(*cur, level_idx) != nullptr) return false;   // never true under widen_mutex_, but explicit

    const uint16_t old_value = cur->levels[level_idx].cfg.valueMin;
    // ONE precondition test, shared with CanRelabelLevelValue -- the merge decides whether
    // to skip resident inserts on the strength of that predicate, so if the two could
    // disagree the body would skip inserts for a relabel that then refuses, losing the
    // routes outright.
    int sibling = -1;
    if (!RelabelPreconditionsOk(cur->levels, level_idx, new_value,
                                level_packed_entry_counts_.get(),
                                level_packed_entry_counts_len_,
                                level_writers_, &sibling))
        return false;
    if (sibling >= 0 && MigrationForLevel(*cur, static_cast<size_t>(sibling)) != nullptr)
        return false;
    if (new_value == old_value) return true;   // already there: nothing to do

    // Config-only successor: the chunk table, lock bitmap and every entry buffer are SHARED
    // with the current layout and are not touched. Only the levels vector is copied, which
    // is what makes this O(levels) instead of O(entries).
    auto next = std::make_unique<Layout>();
    next->levels = cur->levels;
    next->num_chunks = cur->num_chunks;
    next->bit_space_size = cur->bit_space_size;

    const auto relabel = [](LevelConfig& cfg, uint16_t value) {
        // The one-value physical population and its epoch move together.
        // Retargeting only the range would orphan active source membership.
        if (cfg.alt_width_active) {
            if (!cfg.RefreshesValue(cfg.valueMin)) std::abort();
            cfg.refresh_value = value;
            cfg.refresh_members.reset();
        }
        cfg.valueMin = value;
        cfg.valueMax = value;
    };
    relabel(next->levels[level_idx].cfg, new_value);
    if (sibling >= 0) {
        // Swap, do not just overwrite: leaving the sibling on new_value would make
        // LevelForValue's linear scan resolve that id to whichever level it hits first.
        relabel(next->levels[static_cast<size_t>(sibling)].cfg, old_value);
    }
    // value_widths stays WITH THE LEVEL, deliberately: it describes the lookahead width
    // actually stored in these entries, and the entries are not moving. Attaching it to the
    // id instead would hand this generation the dead sibling's widths -- the 4f postmortem
    // failure (a width exceeding the la field makes the insert path shift by a negative
    // count: UB, garbage lookaheads, wrecked fp).

    Layout* published = next.release();
    rcu_assign_pointer(layout_, published);
    TrlSynchronizeRcu();   // readers may still hold the old levels vector

    // Per-VALUE live counts follow the entries to their new id. These live outside the RCU
    // layout and are diagnostics only (regeneration debt), but leaving the population
    // parked on a retired id reports permanent phantom debt.
    const uint64_t moved = value_entries_[old_value].load(std::memory_order_relaxed);
    value_entries_[new_value].store(moved, std::memory_order_relaxed);
    value_entries_[old_value].store(0, std::memory_order_relaxed);

    delete cur;   // struct only: every table it named is now owned by `published`
    g_layout_rebuilds.fetch_add(1, std::memory_order_relaxed);
    {
        struct timespec ts_rl{};
        clock_gettime(CLOCK_MONOTONIC, &ts_rl);
        LogDiagnostic(axiom::LogLevel::Info, "routing", [&](std::ostream& log) {
            axiom::DiagnosticPrintf(log, "[relabel] mono=%.3f value %u -> %u\n",
                    ts_rl.tv_sec + ts_rl.tv_nsec / 1e9, (unsigned)old_value,
                    (unsigned)new_value);
        });
    }
    return true;
}

void TRLMap::SetLevelReadSuppressed(uint32_t level_idx, bool suppressed) {
    PublishLevelMutation([&](std::vector<LevelState>& levels) {
        if (level_idx < levels.size())
            levels[level_idx].cfg.read_suppressed = suppressed;
    });
}

void TRLMap::SetValueReadSuppressed(uint16_t value, bool suppressed) {
    if (value < kTrlMaxValueId) {
        const uint64_t bit = uint64_t{1} << (value & 63u);
        if (suppressed)
            read_suppressed_value_words_[value >> 6].fetch_or(
                bit, std::memory_order_release);
        else
            read_suppressed_value_words_[value >> 6].fetch_and(
                ~bit, std::memory_order_release);
        return;
    }
    // The standalone API also accepts full uint16_t value ranges. Preserve
    // its historical local-mask behavior outside the existing fixed bitmap;
    // do not enlarge the routing representation for the production fast path.
    PublishLevelMutation([&](std::vector<LevelState>& levels) {
        for (LevelState& st : levels) {
            if (value < st.cfg.valueMin || value > st.cfg.valueMax) continue;
            const uint32_t local = static_cast<uint32_t>(value - st.cfg.valueMin);
            if (local >= 64) return;
            const uint64_t bit = uint64_t{1} << local;
            if (suppressed) st.cfg.read_suppressed_values |= bit;
            else st.cfg.read_suppressed_values &= ~bit;
            return;
        }
    });
}

void TRLMap::SeedValueReadSuppression(const LevelConfig& config) {
    // Called only at construction or immediately before publishing a newly
    // appended level. RMW preserves fences for other values sharing the word.
    for (uint32_t local = 0; local < 64; ++local) {
        const uint32_t value = uint32_t{config.valueMin} + local;
        if (value > config.valueMax || value >= kTrlMaxValueId) break;
        if ((config.read_suppressed_values & (uint64_t{1} << local)) != 0)
            read_suppressed_value_words_[value >> 6].fetch_or(
                uint64_t{1} << (value & 63u), std::memory_order_release);
    }
}

uint64_t TRLMap::ValueReadSuppressionMask(const LevelConfig& config) const {
    uint64_t mask = config.read_suppressed_values;
    for (uint32_t local = 0; local < 64; ++local) {
        const uint32_t value = uint32_t{config.valueMin} + local;
        if (value > config.valueMax || value >= kTrlMaxValueId) break;
        const uint64_t bit = uint64_t{1} << local;
        const uint64_t word = read_suppressed_value_words_[value >> 6].load(
            std::memory_order_acquire);
        mask &= ~bit;
        if ((word & (uint64_t{1} << (value & 63u))) != 0) mask |= bit;
    }
    return mask;
}

void TRLMap::ResetLevelSlot(uint32_t level_idx) {
    {
    std::lock_guard<std::mutex> lock(widen_mutex_);   // excludes migrations
    Layout* cur = layout_;
    if (level_idx >= cur->levels.size()) return;
    if (published_source_retirement_refs_[level_idx].load(
            std::memory_order_acquire) != 0) {
        LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
            axiom::DiagnosticPrintf(log,
                         "[trlmap] FATAL level reset raced published source "
                         "retirement level=%u\n",
                         level_idx);
        });
        std::abort();
    }
    const LevelState& st = cur->levels[level_idx];
    uint64_t removed = 0;
    for (uint64_t local = 0; local < st.chunkCount; ++local) {
        const uint64_t c = st.baseChunk + local;
        Chunk* seg = LoadChunkSegment(st.storage->chunk_segs,
                                      local >> kChunkSegLog2);
        if (seg == nullptr) {   // already detached: skip the whole segment
            local = (((local >> kChunkSegLog2) + 1) << kChunkSegLog2) - 1;
            continue;
        }
        Chunk& ch = seg[local & (kChunksPerSeg - 1)];
        LockLayoutChunk(*cur, c);
        removed += ch.elementCount;
        if (ch.entries_handle != 0) {
            TrlEntriesFree(ch.entries_handle);
            TrlStoreEntriesHandle(ch, 0);
        }
        TrlStoreElementCount(ch, 0);
        TrlChunkSetEntriesCapacity(ch, 0);
        ch.bitmap.fill(0);
        // VALIDATE THE RESET. This is the one bitmap-clearing mutation with no structural
        // check, and it runs on the consumed level right after every merge commit -- which
        // is where both observed corruptions appeared. The signature (elementCount ==
        // bitmapOnes with contOnes == 1, and 713 bits vs 554 runends) reads as STALE BITMAP
        // BITS over a correct entry stream, i.e. bits surviving a clear. If a concurrent
        // writer sets a bit between fill(0) and this check, or the fill does not cover what
        // an insert touched, this fires here instead of surfacing minutes later inside an
        // unrelated PutHashBatch.
        if (!ValidateChunkLocked(ch, cur->levels[level_idx].bitsPerEntry,
                                 "reset-level-slot-post", c, diagnostics_.context())) {
            std::abort();
        }
        UnlockLayoutChunk(*cur, c);
    }
    if (removed != 0 && level_idx < level_packed_entry_counts_len_) {
        level_packed_entry_counts_[level_idx].fetch_sub(removed,
                                                        std::memory_order_release);
    }
    // The entire slot is now empty, so none of the values it names can retain
    // live main-index entries. Incremental eager removal intentionally does
    // not zero these counters batch-by-batch; retirement at this exact reset
    // boundary keeps regeneration accounting honest.
    for (uint32_t value = st.cfg.valueMin; value <= st.cfg.valueMax; ++value) {
        if (value < kTrlMaxValueId)
            value_entries_[value].store(0, std::memory_order_relaxed);
        if (value == UINT16_MAX) break;
    }
    }   // widen_mutex_ released -- ReleaseLevelSegments takes it, so it cannot run inside

    // RECLAIM AT THE MOMENT OF EMPTYING, not at the next level-worker poll. Sweeping only
    // per poll let emptied levels pile up between polls: MEASURED at the peak-memory instant
    // of a lazy-segment run, 88 of 144 attached segments were empty -- 2.800 of 11.976
    // bits/entry, and the sole reason that peak exceeded 10. This is the exact point where a
    // slot becomes empty, so releasing here removes the lag rather than shortening it.
    // Cheap: ReleaseLevelSegments re-checks both the entry count and the in-flight writer
    // count and returns immediately if either is non-zero.
    if (LazySegmentsEnabled()) ReleaseLevelSegments(level_idx);
}

bool TRLMap::LazySegmentsEnabled() {
    static const bool on = [] {
        // Lazy materialisation is the production policy: attaching the full
        // chunk-table skeleton at every geometry migration creates large,
        // purely empty transient debt. Keep an explicit zero-valued opt-out
        // for eager-vs-lazy diagnostics.
        const char* e = std::getenv("AXIOM_TRLMAP_LAZY_SEGS");
        return e == nullptr || e[0] != '0';
    }();
    return on;
}

void TRLMap::ReleaseEmptyLevelSegments() {
    if (!LazySegmentsEnabled()) return;
    size_t n;
    { RcuReadGuard rcu; n = rcu_dereference(layout_)->levels.size(); }
    for (uint32_t i = 0; i < n; ++i) ReleaseLevelSegments(i);   // each re-checks emptiness
}

void TRLMap::ReleaseLevelSegments(uint32_t level_idx) {
    g_release_calls.fetch_add(1, std::memory_order_relaxed);
    std::vector<Chunk*> victims;
    {
        std::lock_guard<std::mutex> lock(widen_mutex_);
        Layout* cur = layout_;
        if (level_idx >= cur->levels.size()) return;
        // The packed count is a POST-EMIT add, so it cannot by itself exclude a
        // writer whose bytes are already entering the segment. Atomically close
        // the writer gate from exact zero before detaching. The former load-zero
        // check left a gap before seg_attach_mutex_: a writer could register and
        // populate there, after which this function detached its live segment.
        if (level_idx >= level_packed_entry_counts_len_ ||
            level_packed_entry_counts_[level_idx].load(
                std::memory_order_acquire) != 0 ||
            level_idx >= kTrlMaxLevels) {
            g_release_skipped.fetch_add(1, std::memory_order_relaxed);
            return;   // only an EMPTY, UNWRITTEN slot may be detached
        }
        uint32_t expected_writers = 0;
        if (!level_writers_[level_idx].compare_exchange_strong(
                expected_writers, kLevelWritersClosed,
                std::memory_order_acq_rel, std::memory_order_acquire)) {
            g_release_skipped.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        struct ReopenWriterGate {
            std::atomic<uint32_t>& slot;
            uint32_t closed;
            ~ReopenWriterGate() {
                const uint32_t old = slot.exchange(0, std::memory_order_release);
                if (old != closed) std::abort();
            }
        } reopen{level_writers_[level_idx], kLevelWritersClosed};
        const LevelState& st = cur->levels[level_idx];
        // Attach no longer runs under widen_mutex_ (it would deadlock against the migration
        // loop -- see seg_attach_mutex_), so take that lock here to keep the exclusion the
        // release path depends on. Order widen_mutex_ -> seg_attach_mutex_ matches the
        // global order; attach only ever holds seg_attach_mutex_.
        std::lock_guard<std::mutex> attach_lock(seg_attach_mutex_);
        for (uint64_t s = 0; s < st.storage->num_segs; ++s) {
            Chunk* seg = __atomic_exchange_n(&st.storage->chunk_segs[s],
                                             static_cast<Chunk*>(nullptr),
                                             __ATOMIC_ACQ_REL);
            if (seg != nullptr) victims.push_back(seg);
        }
    }
    if (victims.empty()) return;
    g_seg_frees.fetch_add(victims.size(), std::memory_order_relaxed);
    TrlSynchronizeRcu();   // readers may still hold pointers loaded pre-detach
    for (Chunk* seg : victims) {
        FreeChunkSegment(seg);
    }
}

size_t TRLMap::ReleaseEmptySegmentsInLevel(uint32_t level_idx) {
    if (!LazySegmentsEnabled()) return 0;
    std::vector<Chunk*> victims;
    {
        std::lock_guard<std::mutex> lock(widen_mutex_);
        Layout* cur = layout_;
        if (level_idx >= cur->levels.size() || MigrationForLevel(*cur, level_idx) != nullptr) return 0;
        // The packed count may be nonzero by design: this is incremental
        // reclamation during retirement. Atomically close the same writer gate
        // used by whole-level release; a load-zero check here has the identical
        // check-to-detach race.
        if (level_idx >= kTrlMaxLevels) {
            g_release_skipped.fetch_add(1, std::memory_order_relaxed);
            return 0;
        }
        uint32_t expected_writers = 0;
        if (!level_writers_[level_idx].compare_exchange_strong(
                expected_writers, kLevelWritersClosed,
                std::memory_order_acq_rel, std::memory_order_acquire)) {
            g_release_skipped.fetch_add(1, std::memory_order_relaxed);
            return 0;
        }
        struct ReopenWriterGate {
            std::atomic<uint32_t>& slot;
            uint32_t closed;
            ~ReopenWriterGate() {
                const uint32_t old = slot.exchange(0, std::memory_order_release);
                if (old != closed) std::abort();
            }
        } reopen{level_writers_[level_idx], kLevelWritersClosed};
        const LevelState& st = cur->levels[level_idx];
        std::lock_guard<std::mutex> attach_lock(seg_attach_mutex_);
        for (uint64_t s = 0; s < st.storage->num_segs; ++s) {
            Chunk* seg = LoadChunkSegment(st.storage->chunk_segs, s);
            if (seg == nullptr) continue;
            bool empty = true;
            for (size_t i = 0; i < kChunksPerSeg; ++i) {
                if (seg[i].elementCount != 0 || seg[i].entries_handle != 0) {
                    empty = false;
                    break;
                }
            }
            if (!empty) continue;
            victims.push_back(seg);
            StoreChunkSegment(st.storage->chunk_segs, s, nullptr);
        }
    }
    if (victims.empty()) return 0;
    g_seg_frees.fetch_add(victims.size(), std::memory_order_relaxed);
    TrlSynchronizeRcu();
    for (Chunk* seg : victims) {
        FreeChunkSegment(seg);
    }
    return victims.size();
}

void TRLMap::RebuildLayoutForConfigs(const std::vector<LevelConfig>& new_cfgs,
                                     int widened_level, int narrowed_level, int relad_level,
                                     int resized_empty_level,
                                     bool lazy_regeneration_widen,
                                     bool full_hash_regeneration,
                                     bool hold_background_drain,
                                     std::optional<uint16_t> fresh_output_value) {
    g_layout_rebuilds.fetch_add(1, std::memory_order_relaxed);
    if (const char* trace = std::getenv("AXIOM_LAYOUT_TRACE");
        trace != nullptr && trace[0] == '1') {
        // MISS AUTOPSY: every migration (the ONLY value_widths mutator) with a
        // mono timestamp, so reader-side HOME-NOLA windows can be correlated.
        struct timespec ts_mg{};
        clock_gettime(CLOCK_MONOTONIC, &ts_mg);
        LogDiagnostic(axiom::LogLevel::Info, "routing", [&](std::ostream& log) {
            axiom::DiagnosticPrintf(log,
                    "[layout-mig] mono=%.3f widened=%d narrowed=%d relad=%d resized=%d\n",
                    ts_mg.tv_sec + ts_mg.tv_nsec / 1e9, widened_level, narrowed_level,
                    relad_level, resized_empty_level);
        });
    }
    // widen_mutex_ held by the caller (single layout writer). At most one of
    // widened_level / narrowed_level / relad_level / resized_empty_level may
    // be >= 0 (or none, for append). relad = lookahead-only change (bsp
    // fixed, entries repack width). resized_empty_level (arch v2 4e) = an
    // EMPTY spare slot jumping straight to its populated sibling's geometry
    // at flip time -- nothing to migrate, any multi-bit delta allowed.
    Layout* cur = layout_;
    const int mod_level = (widened_level >= 0)   ? widened_level
                          : (narrowed_level >= 0) ? narrowed_level
                          : (relad_level >= 0)    ? relad_level
                                                  : resized_empty_level;
    if (mod_level >= 0 && MigrationForLevel(*cur, static_cast<size_t>(mod_level)) != nullptr) {
        LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
            axiom::DiagnosticPrintf(log,
                         "[trlmap] FATAL nested geometry migration kind=%llu level=%d\n",
                         static_cast<unsigned long long>(
                             widened_level >= 0 ? 0 : narrowed_level >= 0 ? 1 :
                             relad_level >= 0 ? 2 : resized_empty_level >= 0 ? 3 : 4),
                         widened_level >= 0 ? widened_level :
                             narrowed_level >= 0 ? narrowed_level :
                             relad_level >= 0 ? relad_level : resized_empty_level);
        });
        std::abort();
    }
    // Logical bases after the modified level may shift, but physical storage
    // is level-local, so unrelated levels require no index relocation.
    // f0: operation (0=widen, 1=narrow, 2=rela, 3=resize-empty,
    // 4=add-level); f1 encodes level+1 so zero means no modified old level.
    const uint64_t layout_kind = widened_level >= 0 ? 0
        : narrowed_level >= 0 ? 1
        : relad_level >= 0 ? 2
        : resized_empty_level >= 0 ? 3 : 4;
    uint64_t old_bsp = 0, old_la = 0, old_min = 0, old_max = 0;
    uint64_t new_bsp = 0, new_la = 0, new_min = 0, new_max = 0;
    if (mod_level >= 0 && static_cast<size_t>(mod_level) < cur->levels.size() &&
        static_cast<size_t>(mod_level) < new_cfgs.size()) {
        const auto& old_cfg = cur->levels[static_cast<size_t>(mod_level)].cfg;
        const auto& new_cfg = new_cfgs[static_cast<size_t>(mod_level)];
        old_bsp = old_cfg.bitSpacePower;
        old_la = old_cfg.lookaheadBits;
        old_min = old_cfg.valueMin;
        old_max = old_cfg.valueMax;
        new_bsp = new_cfg.bitSpacePower;
        new_la = new_cfg.lookaheadBits;
        new_min = new_cfg.valueMin;
        new_max = new_cfg.valueMax;
    }
    RecordTrlEvent(DebugFlightKind::kTrlLayoutBegin,
                   {layout_kind, static_cast<uint64_t>(mod_level + 1),
                    cur->levels.size(), new_cfgs.size(), old_bsp, old_la,
                    new_bsp, new_la, old_min, old_max, new_min, new_max});

    // ── Phase A: build EVERYTHING before publishing anything ────────────────
    // Staging tables, the valid array, and all three candidate snapshots
    // (migration, successor, abort-restore) are allocated up front, so once
    // the migration snapshot is published the remaining phases cannot fail on
    // allocation and the abort path itself can never throw.
    auto mig_owner = std::make_unique<MigrationState>();
    MigrationState* mig = mig_owner.get();
    mig->lazy_regeneration_widen = lazy_regeneration_widen;
    mig->lazy_narrow = lazy_regeneration_widen && narrowed_level >= 0;
    mig->full_hash_regeneration = full_hash_regeneration;
    mig->background_drain_held.store(
        hold_background_drain, std::memory_order_relaxed);
    if (hold_background_drain) {
        mig->ownership_epoch = next_migration_ownership_epoch_.fetch_add(
            1, std::memory_order_relaxed);
        if (mig->ownership_epoch == 0) std::abort();
    }
    mig->modified_level = mod_level >= 0
        ? static_cast<uint32_t>(mod_level) : UINT32_MAX;

    uint64_t bit_space_new = 0;
    std::unique_ptr<Layout> snap2_owner;    // live tables + mig visible
    std::unique_ptr<Layout> snap3_owner;    // staging promoted to live
    std::unique_ptr<Layout> restore_owner;  // live tables, mig cleared (abort)
    uint64_t completed_flips = 0;
    try {
        BuildLevelStatesFromConfigs(new_cfgs, &mig->staging_levels, &bit_space_new,
                                    /*enforce_uniform_k=*/false);
        // Carry per-value widths across the migration (BuildLevelStates
        // resets them to the degenerate field width); the widened level's
        // values each lose the promoted bit. An appended level (not present
        // in cur) keeps the degenerate full width — it holds no entries yet.
        for (size_t i = 0; i < cur->levels.size(); ++i) {
            // Carry existing per-value widths forward, but DO NOT shrink the vector back
            // to the old span. BuildLevelStatesFromConfigs sized it to the NEW span
            // (valueMax-valueMin+1); a plain assignment overwrites that with the old
            // size, so a level whose value SPACE just grew (K_t re-graded 2 -> 4) ends up
            // with a 2-entry width registry while ids 2..3 are now nameable. Indexing
            // value_widths[2] then reads out of bounds, the lookahead comparison uses a
            // garbage width, and the filter REJECTS a key that is present -- a false
            // negative, i.e. a missing key. MEASURED: 188-192 misses per 50M churn run,
            // bisected to the re-grade; every pre-existing caller (widen/narrow/relad)
            // keeps the span fixed, which is why this was safe until now.
            // New values start at the full field width: they name runs that do not exist
            // yet, so their entries will be written at the field width when they do.
            {
                const size_t want = mig->staging_levels[i].value_widths.size();
                mig->staging_levels[i].value_widths = cur->levels[i].value_widths;
                if (mig->staging_levels[i].value_widths.size() < want) {
                    mig->staging_levels[i].value_widths.resize(
                        want, mig->staging_levels[i].cfg.lookaheadBits);
                }
            }
        }
        if (widened_level >= 0) {
            const size_t wi = static_cast<size_t>(widened_level);
            const uint32_t old_width = cur->levels[wi].cfg.bitSpacePower;
            const uint32_t new_width =
                mig->staging_levels[wi].cfg.bitSpacePower;
            if (new_width < old_width ||
                (new_width == old_width &&
                 (!lazy_regeneration_widen || full_hash_regeneration ||
                  mig->staging_levels[wi].cfg.lookaheadBits <=
                      cur->levels[wi].cfg.lookaheadBits))) {
                throw std::invalid_argument(
                    "TRLMap: widened level grew neither quotient nor remainder field");
            }
            const uint32_t promoted_bits = new_width - old_width;
            // Every entry loses its promoted valid prefix to the slot index.
            for (size_t vi = 0;
                 vi < mig->staging_levels[wi].value_widths.size(); ++vi) {
                uint8_t& w = mig->staging_levels[wi].value_widths[vi];
                if (w >= promoted_bits) {
                    w = static_cast<uint8_t>(w - promoted_bits);
                    continue;
                }
                const uint32_t value = static_cast<uint32_t>(
                    mig->staging_levels[wi].cfg.valueMin) + vi;
                if (value >= kTrlMaxValueId ||
                    value_entries_[value].load(std::memory_order_relaxed) != 0) {
                    throw std::invalid_argument(
                        "TRLMap: live widened value lacks promoted lookahead bits");
                }
                // No entry carries this dead value. Give its next generation
                // the complete successor field instead of preserving stale
                // debt from an already-retired generation.
                w = mig->staging_levels[wi].cfg.lookaheadBits;
            }
            LevelConfig& widened_cfg = mig->staging_levels[wi].cfg;
            if (widened_cfg.alt_width_active) {
                if (widened_cfg.alt_width < promoted_bits) {
                    throw std::invalid_argument(
                        "TRLMap: alternate width lacks promoted bits");
                }
                widened_cfg.alt_width = static_cast<uint8_t>(
                    widened_cfg.alt_width - promoted_bits);
            }
            if (full_hash_regeneration) {
                // The bottom fold owns a complete full-hash regeneration.
                // Split children initially contain the post-widen old width;
                // newly witnessed routes use the full successor field.  The
                // existing mixed-width epoch represents precisely that
                // bounded interval, without a generation bit per entry.
                auto& widened =
                    mig->staging_levels[static_cast<size_t>(widened_level)];
                if (widened.value_widths.size() != 1) {
                    throw std::invalid_argument(
                        "TRLMap: lazy regeneration widen requires one stable value");
                }
                widened.cfg.alt_width = widened.value_widths.front();
                widened.cfg.alt_width_active = true;
                widened.cfg.refresh_membership_valid = true;
                widened.cfg.refresh_value = widened.cfg.valueMin;
                widened.cfg.refresh_members.reset();
                widened.value_widths.front() = widened.cfg.lookaheadBits;
            }
            if (fresh_output_value) {
                // Only this explicitly fresh value will be produced from
                // full hashes. Preserve every resident's old K, but do not
                // make a brand-new run inherit their regeneration debt.
                // This occurs before ANY staging snapshot is RCU-visible.
                auto& widened = mig->staging_levels[wi];
                const size_t vi = *fresh_output_value - widened.cfg.valueMin;
                widened.value_widths.at(vi) = widened.cfg.lookaheadBits;
            }
        } else if (narrowed_level >= 0) {
            // Every entry gains the demoted slot-parity bit as a new valid bit
            // (mirror of widen; also repays regeneration debt). Bounded by the
            // grown lookahead field: old widths <= la_field_old = la_field_new-1.
            for (uint8_t& w : mig->staging_levels[static_cast<size_t>(narrowed_level)].value_widths) {
                w = static_cast<uint8_t>(w + 1u);
            }
        } else if (relad_level >= 0) {
            // La-only change: bsp fixed, lookahead field resized. Widths clamp to
            // the new field (min): a decrease past a value's width drops its
            // extra valid bits; an increase leaves widths untouched (headroom).
            const uint8_t la_new = new_cfgs[static_cast<size_t>(relad_level)].lookaheadBits;
            for (uint8_t& w : mig->staging_levels[static_cast<size_t>(relad_level)].value_widths) {
                if (w > la_new) w = la_new;
            }
        } else if (resized_empty_level >= 0) {
            // 4f postmortem: the generic carry above copied the DEAD
            // generation's widths into the fresh slot -- decayed values
            // persisted across resets, and a width EXCEEDING the (possibly
            // narrowed) la field made the insert path's
            // `la >> (laBits - w_ins)` shift by a negative count: UB, garbage
            // stored lookaheads, the deterministic 99.14%/4.78 negative-fp
            // wreckage in both gb gates. An EMPTY slot's new generation gets
            // FRESH widths at the new full field, exactly like a new level.
            auto& vw = mig->staging_levels[static_cast<size_t>(resized_empty_level)].value_widths;
            std::fill(vw.begin(), vw.end(),
                      new_cfgs[static_cast<size_t>(resized_empty_level)].lookaheadBits);
        }
        const size_t num_new_chunks =
            static_cast<size_t>((bit_space_new + kTrlSlotsPerChunk - 1) / kTrlSlotsPerChunk);
        if (num_new_chunks == 0) {
            throw std::invalid_argument("TRLMap: staging num_chunks is 0");
        }

        mig->num_staging_chunks = num_new_chunks;
        // Unchanged levels retain the exact same physical chunks and locks.
        // Only a geometry/encoding change receives a successor store; an
        // appended level receives its first store. This is the ownership fact
        // that makes widening local instead of a whole-map relocation.
        for (size_t i = 0; i < mig->staging_levels.size(); ++i) {
            if (i < cur->levels.size() && static_cast<int>(i) != mod_level) {
                mig->staging_levels[i].storage = cur->levels[i].storage;
                mig->staging_levels[i].migration = cur->levels[i].migration;
            } else {
                mig->staging_levels[i].storage = BuildLevelStorageOrThrow(
                    static_cast<size_t>(mig->staging_levels[i].chunkCount));
            }
        }

        if (mod_level >= 0) {
            const LevelState& old_modified = cur->levels[static_cast<size_t>(mod_level)];
            mig->old_chunk_base = old_modified.baseChunk;
            mig->old_num_chunks = static_cast<size_t>(old_modified.chunkCount);
            mig->old_storage = old_modified.storage;
            mig->old_chunk_valid = static_cast<std::atomic<uint8_t>*>(
                std::malloc(sizeof(std::atomic<uint8_t>) * mig->old_num_chunks));
            if (mig->old_chunk_valid == nullptr) throw std::bad_alloc();
            for (size_t i = 0; i < mig->old_num_chunks; ++i)
                new (&mig->old_chunk_valid[i]) std::atomic<uint8_t>(1);

            mig->old_num_segments =
                (mig->old_num_chunks + kChunksPerSeg - 1) >> kChunkSegLog2;
            if (mig->old_num_segments != old_modified.storage->num_segs)
                std::abort();
            mig->old_segment_remaining =
                static_cast<std::atomic<uint16_t>*>(std::malloc(
                    sizeof(std::atomic<uint16_t>) *
                    mig->old_num_segments));
            if (mig->old_segment_remaining == nullptr)
                throw std::bad_alloc();
            for (size_t segment = 0; segment < mig->old_num_segments;
                 ++segment) {
                const size_t first = segment << kChunkSegLog2;
                const size_t count = std::min(
                    kChunksPerSeg, mig->old_num_chunks - first);
                if (count == 0 || count > UINT16_MAX) std::abort();
                new (&mig->old_segment_remaining[segment])
                    std::atomic<uint16_t>(static_cast<uint16_t>(count));
            }
        }
        if (widened_level >= 0) {
            const LevelState& old_widened = cur->levels[static_cast<size_t>(widened_level)];
            mig->widen_old_base_chunk = old_widened.baseChunk;
            mig->widen_old_chunk_count = old_widened.chunkCount;
            mig->widen_frontier.store(
                lazy_regeneration_widen || old_widened.chunkCount == 0
                    ? -1 : static_cast<int64_t>(old_widened.chunkCount - 1),
                std::memory_order_relaxed);
        }

        snap2_owner = std::make_unique<Layout>();
        snap2_owner->levels = cur->levels;  // copy: readers of `cur` may still hold refs
        snap2_owner->num_chunks = cur->num_chunks;
        snap2_owner->bit_space_size = cur->bit_space_size;
        if (mod_level < 0) std::abort();
        snap2_owner->levels[static_cast<size_t>(mod_level)].migration = mig;

        snap3_owner = std::make_unique<Layout>();
        snap3_owner->levels = mig->staging_levels;  // copy: snap2 readers may hold refs into mig's
        snap3_owner->num_chunks = mig->num_staging_chunks;
        snap3_owner->bit_space_size = bit_space_new;

        restore_owner = std::make_unique<Layout>();
        restore_owner->levels = cur->levels;  // copy
        restore_owner->num_chunks = cur->num_chunks;
        restore_owner->bit_space_size = cur->bit_space_size;
    } catch (...) {
        // Nothing published: free whatever staging storage got built and bail.
        UnregisterMigrationTransient(*mig);
        FreeMigrationState(mig);
        RecordTrlEvent(DebugFlightKind::kTrlLayoutBuildAbort,
                       {static_cast<uint64_t>(mod_level + 1)});
        throw;
    }

    for (size_t li = 0; li < mig->staging_levels.size(); ++li) {
        if (static_cast<int>(li) == mod_level) continue;
        mig->staging_levels[li].storage.reset();
        mig->staging_levels[li].migration = nullptr;
    }

    // Publish the migration snapshot and wait one grace period BEFORE moving
    // any data: after this, every reader routes through mig->old_chunk_valid,
    // so no reader still on the steady snapshot can touch a chunk after its
    // entries have been migrated (closes a lost-update window).
    if (lazy_regeneration_widen) RegisterMigrationTransient(*mig);
    Layout* snap2 = snap2_owner.release();
    mig_owner.release();  // ownership follows the modified LevelState
    rcu_assign_pointer(layout_, snap2);
    TrlSynchronizeRcu();
    delete cur;  // struct only — its tables live on in snap2 (and restore/snap3 candidates)

    if (lazy_regeneration_widen) {
        // The migration snapshot is now the durable in-memory owner.  Route
        // work will split old parents on first touch. The governor worker
        // drains an ordinary widen under shared routing access; a bottom
        // regeneration may additionally finish its untouched tail at the
        // full-hash refresh boundary. Candidate snapshot structs below simply
        // drop their shared_ptr references on return; mig retains the
        // successor stores.
        LogDiagnostic(axiom::LogLevel::Info, "routing", [&](std::ostream& log) {
            log << (mig->lazy_narrow ? "[trl-lazy-narrow-begin] level="
                                         : "[trl-lazy-widen-begin] level=")
                      << mod_level
                      << " parents=" << mig->old_num_chunks
                      << " from=" << old_bsp << '/' << old_la
                      << " to=" << new_bsp << '/' << new_la << std::endl;
        });
        return;
    }

    // Retired parents decrement an exact per-segment countdown after releasing
    // their chunk lock. Reclaim in bounded groups: this returns old skeleton
    // pages progressively without paying one RCU grace period per 544-KiB
    // segment.
    constexpr size_t kMigrationReclaimParentBatch =
        16 * kChunksPerSeg;
    auto reclaim_periodically = [&](size_t step) {
        if ((step + 1) % kMigrationReclaimParentBatch == 0) {
            try {
                (void)ReclaimCompletedMigrationSegments();
            } catch (const std::bad_alloc&) {
                // Parent owners have released their locks. Reclaim has also
                // grace-freed any segments detached from earlier levels;
                // retain the remaining mixed authority instead of restoring
                // old parents whose entries have already moved to staging.
                DiagnosticScope diagnostic_scope(diagnostics_.context());
                FailIoTerminal(ENOMEM, "trl-eager-retirement-allocation",
                               io_retry_owner_);
            }
        }
    };

    try {
        // Widen back-to-front. This is the ordering required by eventual
        // in-place index reuse: parent i publishes its eager one-bit children only after
        // every old parent occupying those higher indices has retired. Other
        // migration kinds retain forward order (narrow depends on even-pair
        // leaders consuming their odd sibling).
        const size_t migrate_begin = mod_level >= 0
            ? static_cast<size_t>(snap2->levels[static_cast<size_t>(mod_level)].baseChunk)
            : 0;
        const size_t migrate_count = mod_level >= 0
            ? static_cast<size_t>(snap2->levels[static_cast<size_t>(mod_level)].chunkCount)
            : 0;
        if (relad_level >= 0) {
            try {
                RepackWidthMigrationChunks(*snap2, *mig, static_cast<size_t>(relad_level));
            } catch (const std::bad_alloc&) {
                // Replacement workers already join internally. Post-join
                // retirement bookkeeping may also allocate after flips; the
                // collector retains/frees any detached owners before throw.
                // Neither failure can restore the partly retired old layout.
                DiagnosticScope diagnostic_scope(diagnostics_.context());
                FailIoTerminal(ENOMEM, "trl-rela-retirement-allocation",
                               io_retry_owner_ ? io_retry_owner_ : current_io_retry_context);
            }
        } else for (size_t step = 0; step < migrate_count; ++step) {
            const size_t cidx = widened_level >= 0
                ? migrate_begin + migrate_count - 1 - step : migrate_begin + step;
            const uint32_t chunk_level = LevelForChunkIdxInLayout(cidx, snap2->levels);
            const bool is_widened_level =
                widened_level >= 0 && chunk_level == static_cast<uint32_t>(widened_level);
            const bool is_narrowed_level =
                narrowed_level >= 0 && chunk_level == static_cast<uint32_t>(narrowed_level);
            const bool is_relad_level =
                relad_level >= 0 && chunk_level == static_cast<uint32_t>(relad_level);

            // Resized EMPTY slot (arch v2 4e): nothing to transfer; retire the
            // old chunk. The caller's count==0 test is ADVISORY, not
            // authoritative: inserts bump level_packed_entry_counts_ AFTER
            // writing the chunk and hold no lock this path excludes
            // (width_freeze_ is taken unique by migrations only -- nothing
            // acquires it shared), so an insert that has written but not yet
            // counted is invisible to it. Discarding such a chunk drops the
            // route permanently AND leaves a phantom counter, so
            // entries==disk-KVs still balances -- which is exactly how 2-7
            // unroutable keys per 20M run passed every aggregate gate. Flip
            // under the chunk lock like every other branch, and abort naming
            // the site if the scheduler's ownership contract (no inserts into
            // a level while it is being resized) was violated.
            if (resized_empty_level >= 0 &&
                chunk_level == static_cast<uint32_t>(resized_empty_level)) {
                LockLayoutChunk(*snap2, cidx);
                // DETACHED CHUNK. With lazy segments an empty level holds no storage, and
                // this is the path that resizes an EMPTY level -- so a null segment here is
                // the normal case, not an error. It also cannot hide a dropped route: the
                // check below exists to catch an insert racing the resize, and an insert
                // would have attached the segment via EnsureSegment before emitting, so a
                // still-null segment proves elementCount == 0. Skipping is exactly what the
                // "leaves the level's new chunks empty" contract already specifies.
                // (SIGSEGV here at trl_map.cpp:3022 on the first lazy-segment arm.)
                if (!LayoutChunkSegmentAttached(*snap2, cidx)) {
                    RetireMigrationChunk(*snap2, mig, cidx);
                    UnlockLayoutChunk(*snap2, cidx);
                    (void)CompleteMigrationChunkStorageRelease(*snap2, mig, cidx);
                    reclaim_periodically(step);
                    continue;
                }
                const uint32_t ec_resized = ChunkAt(*snap2, cidx).elementCount;
                if (ec_resized != 0) {
                    LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
                        axiom::DiagnosticPrintf(log,
                                     "[trlmap] FATAL resize-empty would discard %u entries: "
                                     "chunk %llu level %d (insert raced ResizeEmptyLevel)\n",
                                     ec_resized, static_cast<unsigned long long>(cidx),
                                     resized_empty_level);
                    });
                    std::abort();
                }
                RetireMigrationChunk(*snap2, mig, cidx);
                UnlockLayoutChunk(*snap2, cidx);
                (void)CompleteMigrationChunkStorageRelease(*snap2, mig, cidx);
                reclaim_periodically(step);
                continue;
            }

            // DETACHED SLOT: the changed level has no source segment for this
            // chunk, so retire its authority byte without allocating either
            // side. Lazy successor storage remains detached until first write.
            if (!LayoutChunkSegmentAttached(*snap2, cidx)) {
                RetireMigrationChunk(*snap2, mig, cidx);
                (void)CompleteMigrationChunkStorageRelease(*snap2, mig, cidx);
                reclaim_periodically(step);
                continue;
            }

            // Narrow merges sibling pairs (2m, 2m+1) -> child m. The even chunk
            // is the pair leader; the odd sibling is consumed there, so skip it
            // entirely (the leader already retired it). Checked before locking.
            if (is_narrowed_level) {
                const uint64_t local_i = cidx - snap2->levels[chunk_level].baseChunk;
                if (local_i & 1ULL) {
                    reclaim_periodically(step);
                    continue;
                }
            }

            LockLayoutChunk(*snap2, cidx);
            Chunk& ch = ChunkAt(*snap2, cidx);

            if (is_widened_level) {
                const uint64_t local_i = cidx - mig->widen_old_base_chunk;
                const int64_t frontier = mig->widen_frontier.load(
                    std::memory_order_acquire);
                if (frontier != static_cast<int64_t>(local_i)) {
                    LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
                        axiom::DiagnosticPrintf(log,
                                     "[trlmap] FATAL unordered widen frontier: "
                                     "local=%llu frontier=%lld\n",
                                     static_cast<unsigned long long>(local_i),
                                     static_cast<long long>(frontier));
                    });
                    std::abort();
                }
            }

            if (is_narrowed_level) {
                // ── Merge-repack (pair leader) ───────────────────────────
                // Lock the odd sibling, merge both live chunks into one child,
                // then retire the sibling here; the loop tail retires this
                // (leader) chunk. Two live locks taken in ascending order.
                const uint64_t local_i = cidx - snap2->levels[chunk_level].baseChunk;
                const uint64_t sib = cidx + 1;
                LockLayoutChunk(*snap2, sib);
                Chunk& sch = ChunkAt(*snap2, sib);
                MergeRepackNarrowedChunk(*snap2, *mig, static_cast<size_t>(narrowed_level),
                                         local_i / 2);
                RetireMigrationChunk(*snap2, mig, sib);
                mig->flips.fetch_add(1, std::memory_order_relaxed);
                if (sch.entries_handle != 0) TrlEntriesFree(sch.entries_handle);
                TrlStoreEntriesHandle(sch, 0);
                TrlChunkSetEntriesCapacity(sch, 0);
                TrlStoreElementCount(sch, 0);
                sch.bitmap = {};
                UnlockLayoutChunk(*snap2, sib);
                (void)CompleteMigrationChunkStorageRelease(*snap2, mig, sib);
            } else if (is_widened_level) {
                // ── Split-repack ─────────────────────────────────────────
                // Sequential stream split into the two exclusive children;
                // exact-size allocation, append-only writes (no positional
                // scans, no shifts). Pins its own handles; throw-safe.
                if (ch.elementCount > 0) {
                    try {
                        SplitRepackWidenedChunk(*snap2, *mig,
                            static_cast<size_t>(widened_level), cidx);
                    } catch (const std::bad_alloc&) {
                        // Split has released its pins and rolled back only
                        // this parent's unpublished children. Earlier parents
                        // have already transferred authority to staging, so
                        // the generic old-layout rollback would lose routes.
                        UnlockLayoutChunk(*snap2, cidx);
                        DiagnosticScope diagnostic_scope(diagnostics_.context());
                        FailIoTerminal(ENOMEM, "trl-eager-widen-allocation",
                                       io_retry_owner_);
                    }
                }
            } else if (is_relad_level) {
                // ── La-repack ────────────────────────────────────────────
                // Same slots/bitmap/count; entries repacked to the new bpe.
                ReLaRepackChunk(*snap2, *mig, static_cast<size_t>(relad_level), cidx);
            }

            // Old-table chunk is no longer authoritative: Get/Put route to
            // staging for this index. The flip happens under this chunk's
            // lock, so a reader that locked the chunk and rechecked valid
            // cannot race it. Free the repack parent's buffer now (transfer
            // path nulled the handle) so we never hold a duplicate.
            RetireMigrationChunk(*snap2, mig, cidx);
            if (is_widened_level) {
                const uint64_t local_i = cidx - mig->widen_old_base_chunk;
                // Splits are strictly descending within this level. Publishing
                // the frontier after the children and valid-bit flip gives a
                // compact ownership description usable by the in-place path.
                mig->widen_frontier.store(
                    local_i == 0 ? -1 : static_cast<int64_t>(local_i - 1),
                    std::memory_order_release);
            }
            mig->flips.fetch_add(1, std::memory_order_relaxed);
            if (ch.entries_handle != 0) {
                TrlEntriesFree(ch.entries_handle);
            }
            TrlStoreEntriesHandle(ch, 0);
            TrlChunkSetEntriesCapacity(ch, 0);
            TrlStoreElementCount(ch, 0);
            ch.bitmap = {};
            UnlockLayoutChunk(*snap2, cidx);
            (void)CompleteMigrationChunkStorageRelease(*snap2, mig, cidx);
            reclaim_periodically(step);
        }

        // ── Phase C: promote staging to live ────────────────────────────────
        // Publish the successor snapshot, wait one grace period, then free
        // everything only the migration snapshot references. No lock-all
        // sweep: in-flight staging writers (snap2 readers) and new live
        // writers (snap3 readers) serialize on the SAME lock array, which
        // transfers ownership to snap3 and stays valid throughout.
        std::vector<Chunk*> final_old_segments;
        try {
            CollectCompletedMigrationSegments(mig, &final_old_segments);
        } catch (const std::bad_alloc&) {
            // The empty vector reserves before the first detach. Every
            // parent has already flipped, so its attached old skeleton and
            // authoritative successor must stay owned by the mixed snapshot.
            DiagnosticScope diagnostic_scope(diagnostics_.context());
            FailIoTerminal(ENOMEM, "trl-final-retirement-allocation",
                           io_retry_owner_);
        }
        Layout* snap3 = snap3_owner.release();
        rcu_assign_pointer(layout_, snap3);
        TrlSynchronizeRcu();
        g_seg_frees.fetch_add(final_old_segments.size(),
                              std::memory_order_relaxed);
        for (Chunk* segment : final_old_segments)
            FreeChunkSegment(segment);

        completed_flips = mig->flips.load(std::memory_order_relaxed);
        FreeLayoutTables(snap2);  // releases old level stores after last shared reference
        mig->num_staging_chunks = 0;
        UnregisterMigrationTransient(*mig);
        FreeMigrationState(mig);  // old_chunk_valid array
        delete mig;
        delete snap2;

        // Append grows the active counter length (fixed-capacity array, slots
        // beyond the old length are zero; single writer under widen_mutex_).
        if (new_cfgs.size() > level_packed_entry_counts_len_) {
            for (size_t i = level_packed_entry_counts_len_; i < new_cfgs.size(); ++i) {
                level_packed_entry_counts_[i].store(0, std::memory_order_relaxed);
            }
            level_packed_entry_counts_len_.store(new_cfgs.size(),
                                                 std::memory_order_release);
        }
        // NO recount here: migrations are level-local (widen/narrow/rela never
        // move entries between levels), so the incremental counters are exact
        // — and with compaction/migration interleaving, a recount (zero-then-
        // re-add over a chunk walk) races concurrent inserts/removes and LOSES
        // their updates (measured: a single lost decrement made the counter
        // read one above the on-disk truth, tripping the entries==disk-KVs
        // invariant). The abort path still drops migrated entries (documented
        // pre-existing semantics); nothing on the success path drifts.

        uint64_t committed_bsp = 0, committed_la = 0;
        uint64_t committed_min = 0, committed_max = 0;
        if (mod_level >= 0 && static_cast<size_t>(mod_level) < new_cfgs.size()) {
            const auto& cfg = new_cfgs[static_cast<size_t>(mod_level)];
            committed_bsp = cfg.bitSpacePower;
            committed_la = cfg.lookaheadBits;
            committed_min = cfg.valueMin;
            committed_max = cfg.valueMax;
        }
        RecordTrlEvent(DebugFlightKind::kTrlLayoutCommit,
                       {static_cast<uint64_t>(mod_level + 1), new_cfgs.size(),
                        completed_flips, committed_bsp, committed_la,
                        committed_min, committed_max});
    } catch (const IoShutdownError&) {
        // Width-repack lanes have all joined and released their pins, locks
        // and transient credit. A serial eager split has released its current
        // parent lock and unpublished child owners before reaching this catch.
        // Keep the published mixed snapshot: flipped
        // parents are already gone and their successors are authoritative.
        // The owner is terminal; joined shutdown destroys both stores through
        // the existing MigrationState lifetime. Never fabricate a rollback.
        throw;
    } catch (...) {
        // Restore a steady snapshot with the (pre-allocated) live tables and
        // no migration state, wait out readers of the migration snapshot,
        // then free staging. Entries already migrated are dropped — same
        // semantics as the previous abort path; realistically nothing in the
        // migration loop throws.
        Layout* restore = restore_owner.release();
        rcu_assign_pointer(layout_, restore);
        TrlSynchronizeRcu();
        UnregisterMigrationTransient(*mig);
        FreeMigrationState(mig);  // staging tables + valid array (still owned by mig)
        delete mig;
        delete snap2;  // struct only — live tables transferred to `restore`
        RecordTrlEvent(DebugFlightKind::kTrlLayoutAbort,
                       {static_cast<uint64_t>(mod_level + 1)});
        throw;
    }
}

// One map, one hash-output space. Every nonempty level uses this same integral
// K, so a lookup behaves as probing partitions of one quotient-maplet rather
// than summing independently tuned per-level filters.
//
// QUERY FPR is governed by DISTINCT key hashes, not physical version-routes.
// Copies of one key in several LSM runs carry the same K-bit prefix: for a
// negative query their match events are perfectly correlated. They increase
// mean false candidates (and disk probes) but count once toward the probability
// of getting at least one candidate. Treating every physical copy as an
// independent event made K jump one bit at ordinary churn space amplification
// and drove a 5% query target down near 2.5% at rest.
static int ComputeGlobalContractK(uint64_t distinct_hashes, double query_p) {
    if (query_p <= 0.0 || distinct_hashes == 0) return 0;
    // If matches are Poisson with mean lambda=U/2^K, then
    // P(at least one) = 1-exp(-lambda). Use the exact inversion rather than
    // the small-p approximation lambda~=p.
    const double lambda_budget = -std::log1p(-std::min(query_p, 0.999999999));
    if (!(lambda_budget > 0.0)) return 0;
    int k = static_cast<int>(std::ceil(
        std::log2(static_cast<double>(distinct_hashes) / lambda_budget)));
    if (k < 2) k = 2;
    if (k > 64) k = 64;
    return k;
}

uint8_t TRLMap::MemoryOptimalBitSpacePower(uint64_t physical_entries,
                                            uint32_t contract_keff) {
    return MemoryOptimalBitSpacePower(physical_entries, contract_keff, 60u);
}

uint8_t TRLMap::MemoryOptimalBitSpacePower(uint64_t physical_entries,
                                            uint32_t contract_keff,
                                            uint32_t max_quotient_bits) {
    // A legal layout has at least one 2^10-slot chunk and at least one
    // lookahead bit.  For tiny contracts the structural floor necessarily
    // carries more than the requested K; this matches the existing layout
    // invariant and is the only representable choice.
    constexpr uint32_t kMinBsp = kTrlSlotsPerChunkLog2;
    if (physical_entries == 0 || contract_keff <= kMinBsp)
        return static_cast<uint8_t>(kMinBsp);

    const uint32_t min_bsp = std::max<uint32_t>(
        kMinBsp, contract_keff > 56u ? contract_keff - 56u : kMinBsp);
    const uint32_t max_bsp = std::min({60u, contract_keff - 1u,
                                      std::max(kMinBsp, max_quotient_bits)});
    if (min_bsp > max_bsp) return static_cast<uint8_t>(kMinBsp);

    using Cost = unsigned __int128;
    const Cost handle_slot_bits = Cost{TrlEntriesHandleSlotBytes()} * Cost{8};
    Cost best_cost = ~Cost{0};
    uint32_t best_bsp = min_bsp;
    for (uint32_t bsp = min_bsp; bsp <= max_bsp; ++bsp) {
        const uint64_t chunks = uint64_t{1} <<
            (bsp - kTrlSlotsPerChunkLog2);
        // Segment allocation is the physical table cost.  The final partial
        // segment consumes a complete kChunksPerSeg array and is reported as
        // segment_slack_bytes by the resident-memory ledger.
        const uint64_t allocated_chunks =
            ((chunks + kChunksPerSeg - 1u) / kChunksPerSeg) * kChunksPerSeg;
        const uint32_t lookahead = contract_keff - bsp;
        const Cost packed_variable_bits =
            Cost{physical_entries} * Cost{lookahead};
        const Cost table_bits = Cost{allocated_chunks} *
            Cost{sizeof(Chunk)} * Cost{8};
        const Cost lock_bits = Cost{chunks} * Cost{8};
        // Every nonempty entry buffer owns an allocator handle in addition
        // to the id stored in Chunk. With only the total population known,
        // min(entries, nominal chunks) bounds the number of such buffers;
        // densely populated maps attain it. Segment-padding chunks have no
        // entries buffer and must not acquire a fictitious handle charge.
        // This models live handle cells, not retained allocator high-water
        // pages: the latter depend on history, not the candidate geometry.
        const Cost handle_bits =
            Cost{std::min(physical_entries, chunks)} * handle_slot_bits;
        const Cost cost = packed_variable_bits + table_bits + lock_bits +
            handle_bits;
        // If byte cost is exactly tied, prefer more quotient bits: it shortens
        // the in-memory slot scan without changing resident memory.
        if (cost < best_cost || (cost == best_cost && bsp > best_bsp)) {
            best_cost = cost;
            best_bsp = bsp;
        }
    }
    return static_cast<uint8_t>(best_bsp);
}

uint32_t TRLMap::ContractKeffForLevel(uint32_t level_index, uint64_t n_projected,
                                      const std::vector<uint32_t>& consumed,
                                      bool diagnostics) const {
    const double p = level_load_governor_fpr_;
    const size_t L = level_packed_entry_counts_len_;
    if (level_index >= L) return 1;
    // Fixed-first mode still has one map-wide K: inherit the current unified
    // hash-output width.  Returning zero here made empty-destination birth
    // clamp to bsp+1, silently creating K=18 levels inside a K=22 map whenever
    // the fractional/FPR governor was disabled.  K is never "disabled"; only
    // the optimizer is.
    if (p <= 0.0) {
        uint32_t fixed_k = 1;
        RcuReadGuard rcu;
        const Layout& lay = *rcu_dereference(layout_);
        for (const LevelState& level : lay.levels) {
            fixed_k = std::max(
                fixed_k,
                static_cast<uint32_t>(level.cfg.bitSpacePower) +
                    static_cast<uint32_t>(level.cfg.lookaheadBits));
        }
        return std::max(
            fixed_k,
            regeneration_keff_floor_.load(std::memory_order_relaxed));
    }
    std::vector<uint64_t> counts(L, 0);
    const uint64_t zero_mask = contract_zero_mask_.load(std::memory_order_relaxed);
    for (size_t i = 0; i < L; ++i) {
        counts[i] = (zero_mask >> i) & 1ULL
                        ? 0   // pending output: transient copy of live inputs
                        : level_packed_entry_counts_[i].load(std::memory_order_relaxed);
    }
    counts[level_index] = n_projected;
    for (uint32_t c : consumed)
        if (c < L && c != level_index) counts[c] = 0;
    const uint64_t distinct_estimate = GetDistinctHashEstimate();
    // At the very first generation birth the sketch is necessarily empty
    // because no route has been emitted yet. The witnessed output population
    // is the only available bound. Once any hashes have been observed, use the
    // sketch alone: n_projected is a PHYSICAL route count and reintroducing it
    // would count duplicate versions independently.
    const uint64_t query_population = distinct_estimate != 0
        ? static_cast<uint64_t>(std::ceil(
              static_cast<double>(distinct_estimate) * 1.03))
        : n_projected;
    const int global_k = ComputeGlobalContractK(query_population, p);
    bool stable_value_level = false;
    {
        RcuReadGuard rcu;
        const Layout& lay = *rcu_dereference(layout_);
        if (level_index < lay.levels.size()) {
            const LevelConfig& cfg = lay.levels[level_index].cfg;
            stable_value_level = cfg.valueBits == 0 && cfg.valueMin == cfg.valueMax;
        }
    }
    if (stable_value_level && diagnostics) {
        LogDiagnostic(axiom::LogLevel::Info, "routing", [&](std::ostream& log) {
            log << "[trl-contract] level=" << level_index << " p=" << p
                      << " counts=[";
            for (uint64_t c : counts) log << " " << c;
            log << " ] distinct-hll=" << distinct_estimate
                      << " query-pop-upper=" << query_population
                      << " global-k=" << global_k << std::endl;
        });
    }
    return std::max(
        static_cast<uint32_t>(std::max(1, global_k)),
        regeneration_keff_floor_.load(std::memory_order_relaxed));
}

void TRLMap::SetRegenerationKeffFloor(uint32_t keff) {
    keff = std::min<uint32_t>(keff, 64u);
    uint32_t observed = regeneration_keff_floor_.load(
        std::memory_order_relaxed);
    while (keff > observed &&
           !regeneration_keff_floor_.compare_exchange_weak(
               observed, keff, std::memory_order_release,
               std::memory_order_relaxed)) {}
}

void TRLMap::SetLevelEffectiveK(uint32_t level_index, uint32_t keff) {
    uint32_t bsp = 0;
    {
        std::unique_lock<std::shared_mutex> freeze(width_freeze_);
        std::lock_guard<std::mutex> lock(widen_mutex_);
        Layout* cur = layout_;
        if (MigrationForLevel(*cur, level_index) != nullptr && MigrationForLevel(*cur, level_index)->lazy_regeneration_widen &&
            MigrationForLevel(*cur, level_index)->full_hash_regeneration &&
            MigrationForLevel(*cur, level_index)->modified_level == level_index) {
            const LevelState& staged = MigrationForLevel(*cur, level_index)->staging_levels[level_index];
            bsp = staged.cfg.bitSpacePower;
            uint32_t la = keff > bsp ? keff - bsp : 1u;
            if (bsp + la > 64u) la = 64u - bsp;
            la = std::clamp<uint32_t>(la, 1u, 56u);
            if (la == staged.cfg.lookaheadBits) return;
            // Successor metadata is immutable once the migration snapshot is
            // published.  The preparatory widen derives its field from the
            // already-raised map-wide K; a different K here means the caller
            // attempted to change the contract between preparation and the
            // regeneration it causally belongs to.  Do not mutate an
            // RCU-visible staging LevelState in place.
            LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
                axiom::DiagnosticPrintf(log,
                             "[trlmap] FATAL lazy-widen K changed after preparation "
                             "level=%u prepared=%u/%u requested-k=%u requested-la=%u\n",
                             level_index, static_cast<unsigned>(bsp),
                             static_cast<unsigned>(staged.cfg.lookaheadBits),
                             keff, static_cast<unsigned>(la));
            });
            std::abort();
        }
    }
    {
        RcuReadGuard rcu;
        const Layout& lay = *rcu_dereference(layout_);
        if (level_index >= lay.levels.size()) return;
        bsp = lay.levels[level_index].cfg.bitSpacePower;
    }
    uint32_t la = keff > bsp ? keff - bsp : 1u;
    if (bsp + la > 64u) la = 64u - bsp;
    (void)RelaLevelBitspace(level_index, la, /*blocking=*/true);
}

void TRLMap::MarkMergeTransition(const std::vector<uint32_t>& zero_levels,
                                 const std::vector<uint32_t>& freeze_levels) {
    uint64_t z = 0, f = 0;
    for (uint32_t l : zero_levels)   if (l < 64) z |= (1ULL << l);
    for (uint32_t l : freeze_levels) if (l < 64) f |= (1ULL << l);
    contract_zero_mask_.fetch_or(z, std::memory_order_relaxed);
    // Publish the global actuator gate before the scheduler can dispatch route
    // work belonging to this transition. The governor pairs this with acquire.
    action_freeze_mask_.fetch_or(f, std::memory_order_release);
}

void TRLMap::UnmarkMergeTransition(const std::vector<uint32_t>& zero_levels,
                                   const std::vector<uint32_t>& freeze_levels) {
    uint64_t z = 0, f = 0;
    for (uint32_t l : zero_levels)   if (l < 64) z |= (1ULL << l);
    for (uint32_t l : freeze_levels) if (l < 64) f |= (1ULL << l);
    contract_zero_mask_.fetch_and(~z, std::memory_order_relaxed);
    action_freeze_mask_.fetch_and(~f, std::memory_order_release);
}

void TRLMap::LevelLoadWorkerMain() {
    while (!level_load_stop_.load(std::memory_order_relaxed)) {
        std::this_thread::sleep_for(level_load_poll_period_);
        if (level_load_stop_.load(std::memory_order_relaxed)) break;
        // Cold, owner-local fixture hook. Production leaves it null; a test
        // can hold a real foreground waiter before exercising terminal wake.
        if (io_retry_owner_ && io_retry_owner_->InjectForTesting("trl-governor-invariant"))
            FailReadInvariant("trl-governor-invariant");

        // A published quotient migration is valid for ordinary readers and route
        // writers. Finish its remaining parents here under shared admission,
        // then let the next poll derive the next geometry decision. This keeps
        // each level's migration independent and removes the former O(N)
        // exclusive rewrite from the governor action.
        try {
            if (DrainLazyWidenMigration()) {
                governor_settled_.store(false, std::memory_order_relaxed);
                continue;
            }
        } catch (const std::bad_alloc&) {
            // Authority flips happen only after a complete successor exists.
            // Preserve the mixed layout and retry at the existing poll period.
            governor_settled_.store(false, std::memory_order_relaxed);
            LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
                log << "TRLMap migration allocation failed; retrying"
                          << std::endl;
            });
            continue;
        }

        // MAKE THE RELEASE STICK. ReleaseLevelSegments already detaches an emptied slot
        // after a merge consumes it, but every layout rebuild re-materialises the whole
        // skeleton via AllocChunkSegs, and rebuilds outnumber releases 104:20 (measured
        // 2026-08-02), so spares come straight back. Sweeping once per poll from THIS
        // thread is safe: it is the only layout writer and holds no lock here, so the
        // widen_mutex_ that ReleaseLevelSegments takes cannot self-deadlock.
        // No-op unless AXIOM_TRLMAP_LAZY_SEGS=1.
        ReleaseEmptyLevelSegments();

        const double param = level_load_widen_threshold_;
        if (param <= 0.0 && level_load_governor_fpr_ <= 0.0) continue;

        // This thread is the (only) layout writer: it must NOT hold a
        // read-side section across WidenLevelBitspace (which calls
        // synchronize_rcu). Scope the guard to the metric reads only.
        size_t nlevels;
        {
            RcuReadGuard rcu;
            nlevels = rcu_dereference(layout_)->levels.size();
        }
        if (nlevels == 0 || level_packed_entry_counts_len_ != nlevels) continue;

        // Governor debounce state grows with the (append-only) level count.
        ++governor_poll_;  // global poll counter for per-level migration cooldown
        bool governor_pass_unsettled = false;  // any level needing an actionable migration this pass
        int K_target = 0;  // 0 = no distinct hashes yet: nothing to size
        if (level_load_governor_fpr_ > 0.0) {
            if (governor_prev_target_.size() < nlevels) {
                governor_prev_target_.resize(nlevels, -1);
                governor_stable_.resize(nlevels, 0);
                governor_last_migrate_.resize(nlevels, -1000000);
            }
            // K sets negative-query FPR from DISTINCT key hashes. Physical
            // version-route copies are deliberately absent: their fingerprint
            // events are correlated, though they still count independently in
            // mean-candidate and memory metrics. The 3% upper margin is ~3.7
            // standard errors for the 16K-register sketch.
            const uint64_t distinct_estimate = GetDistinctHashEstimate();
            const uint64_t query_population = static_cast<uint64_t>(
                std::ceil(static_cast<double>(distinct_estimate) * 1.03));
            K_target = ComputeGlobalContractK(query_population,
                                              level_load_governor_fpr_);
        }

        // BACKGROUND GEOMETRY YIELDS TO THE WHOLE COMPACTION TRANSITION, not
        // merely the levels named by it. Widen/narrow/rela all rebuild through
        // one map-wide width_freeze_. Letting the governor migrate an unrelated
        // level in a gap between route tasks therefore blocks the next wave of
        // shared sweep acquisitions for the full repack. Measured at 200M:
        // making rela try-lock removed the queued-writer convoy but still left
        // 209.13 aggregate worker-seconds here because successful migrations
        // slipped into those gaps. A transition is already the correctness and
        // sizing boundary; defer the optional background actuator episode until
        // every transition mask clears. Required compaction-owned geometry
        // continues through its explicit blocking call sites.
        if (action_freeze_mask_.load(std::memory_order_acquire) != 0) {
            if (level_load_governor_fpr_ > 0.0) {
                governor_transition_deferrals_.fetch_add(
                    1, std::memory_order_relaxed);
                governor_settled_.store(false, std::memory_order_relaxed);
            }
            continue;
        }

        for (size_t level_index = 0; level_index < nlevels; ++level_index) {
            if (level_load_stop_.load(std::memory_order_relaxed)) break;
            uint64_t c;
            uint32_t bpe;
            uint32_t bsp_cur;
            uint32_t la_cur;
            bool stable_value_level = false;
            // WIDEN REQUIRES THE LEVEL TO BE OUT OF REGENERATION DEBT ENTIRELY, i.e. every
            // value already at the FIELD width. Widening decrements EVERY value's registry
            // width, so this is what keeps registry == field for all values, and therefore
            // effective K == field K.
            //
            // The old gate only refused when some value was ALREADY at 0, which let a widen
            // take a value from 1 to 0 -- an entry with no fingerprint beyond the slot
            // index. MEASURED consequence (probesplit.log, wasted probes split by cause):
            // every wasted probe was a fingerprint false positive -- stale routes 0.0000,
            // retry re-probes 0.0002 -- at 0.1248/Get against the map's own field-width
            // prediction of 0.028-0.048. L1 was sitting at w0=2 wmin=0 against a field la
            // of 6, so those values' entries discriminated on bsp alone (K=24, not 30), and
            // a quarter of L1's 14.3M entries at K=24 is 0.21 false candidates by itself --
            // more than the whole measured residual.
            //
            // Cost of the stricter gate: bsp cannot track n while any debt is outstanding,
            // so fill runs higher. That is the right trade -- fill costs SLOTS (memory),
            // drained width costs FPR, and the FPR-vs-memory guarantee is the contract the
            // TRLMap exists to keep. Repayment comes from compaction (NotifyBucketCreated
            // restores one value to full per bucket creation) and from narrow (+1 to all).
            bool can_widen = true;
            uint32_t widen_budget = UINT32_MAX;
            {
                RcuReadGuard rcu;
                const Layout& lay = *rcu_dereference(layout_);
                if (level_index >= lay.levels.size()) break;
                c = lay.levels[level_index].chunkCount;
                bpe = lay.levels[level_index].bitsPerEntry;
                bsp_cur = lay.levels[level_index].cfg.bitSpacePower;
                la_cur = lay.levels[level_index].cfg.lookaheadBits;
                stable_value_level =
                    lay.levels[level_index].cfg.valueBits == 0 &&
                    lay.levels[level_index].cfg.valueMin ==
                        lay.levels[level_index].cfg.valueMax;
                // >= 1, not >= field. Requiring full repayment blocked widen so hard that
                // bsp starved: L1 sat at bsp21 with fill 6.66 (needs ~24). Measured
                // widengate.log -- it did eliminate width drain (w0=0, measurement matched
                // the field-width model) but the field itself collapsed, so wasted probes
                // went 0.1248 -> 0.1968-0.2417. Net worse. bsp must be free to track n;
                // the contract is held by la = K_target - bsp_eff instead.
                for (uint8_t w : lay.levels[level_index].value_widths) {
                    widen_budget = std::min<uint32_t>(widen_budget, w);
                    if (w < 1) can_widen = false;
                }
            }
            if (c == 0) continue;
            // Stable-value levels have no bucket-creation event that can repay a
            // widen.  Their exact replacement merge owns geometry changes and
            // immediately re-witnesses the complete output hash stream.
            if (stable_value_level) continue;
            // In-transition level (merge input being consumed or output being
            // filled): geometry actions deferred until the merge commits and
            // the mask clears — a mid-window migration would act on the
            // doubled overlap population and fight the flip-site birth.
            if (level_index < 64 &&
                ((action_freeze_mask_.load(std::memory_order_relaxed) >>
                  level_index) & 1ULL)) {
                if (level_index < governor_stable_.size())
                    governor_stable_[level_index] = 0;
                continue;
            }
            const uint64_t n = level_packed_entry_counts_[level_index].load(std::memory_order_relaxed);

            // ── K-governor ────────────────────────────────────────────────────
            // Two independent decisions (docs/trlmap_k_governor.md):
            //   (a) one K from distinct hashes sets query FPR — the SUM bsp+la.
            //   (b) split K into (bsp, la) per level to minimise physical
            //       resident bytes: packed lookahead + allocated Chunk segments
            //       + locks + live allocator handles. Fixed continuation/value
            //       bits cancel between candidates. No future level population
            //       enters this cost.
            // Actuators: bsp via widen/narrow (both preserve/restore K), la via
            // rela. One migration per poll; act only after the derived target has
            // held steady (debounce) so we ignore transient N swings.
            if (level_load_governor_fpr_ > 0.0) {
                if (n == 0) { governor_stable_[level_index] = 0; continue; }
                const int bsp_min = static_cast<int>(kTrlSlotsPerChunkLog2);  // >= 1 chunk
                const int la_floor = 1;
                const int la_ceil = 56;

                int la_t = la_cur;
                int protected_k = static_cast<int>(bsp_cur + la_cur);
                int level_k_target = K_target;
                const int regeneration_floor = static_cast<int>(
                    regeneration_keff_floor_.load(std::memory_order_acquire));
                // The floor is deliberately sticky only after this level has
                // acquired it at a full-hash regeneration boundary.  Applying
                // it to every older populated level would merely move the same
                // O(N) work from cleanup into foreground.
                if (regeneration_floor > level_k_target &&
                    protected_k >= regeneration_floor) {
                    level_k_target = regeneration_floor;
                }

                // No K yet (empty sketch, no regeneration floor): the split
                // has no contract to preserve, so there is nothing to size.
                if (level_k_target <= 0) {
                    governor_stable_[level_index] = 0;
                    continue;
                }
                int bsp_t = static_cast<int>(MemoryOptimalBitSpacePower(
                    n, static_cast<uint32_t>(level_k_target)));

                if (level_k_target > 0) {
                    // la ABSORBS the per-level bsp difference so that K is UNIFORM
                    // across levels at K_target = log2(n_TOTAL/p).
                    //
                    // The previous form set la = log2(f/p) from the per-level algebra
                    //     K = log2(n_level/p), bsp = log2(n_level/f)  =>  la = log2(f/p)
                    // and concluded that n cancels, so la is a constant of (f,p). That
                    // cancellation only holds if the level IS the whole map. Applied
                    // per level it pins EVERY level's false-candidate rate to p, so a
                    // query pays p at each of L levels and the map delivers L*p, not p:
                    // at f=0.5, p=0.05, la=4 and four levels, that is 0.20 wasted
                    // probes/Get BY DESIGN. Measured 0.33 (the rest being drained
                    // registry widths) against a 5% contract.
                    //
                    // The contract is global -- one FPR for a lookup, not per level --
                    // so K must come from n_TOTAL and la is then whatever makes each
                    // level reach it:
                    //     K   = log2(n_total/p)          uniform, grows as the DB grows
                    //     bsp = log2(n_level/f)          tracks THIS level's population
                    //     la  = K - bsp = log2((n_total/n_level) * (f/p))
                    // A shallow level holds fewer entries, so it gets a smaller bsp and
                    // must carry MORE lookahead; the deepest level (n_level ~ n_total)
                    // converges to log2(f/p). That is the geometry measured healthy on
                    // this workload: L0 21+9, L1 24+6, L2 26+4, L3 25+5, K=30 uniform.
                    //
                    // bsp_t is selected from the modeled resident-byte exchange:
                    // moving one bit from lookahead into quotient space saves
                    // one packed bit per physical route, but doubles that
                    // level's Chunk/lock space and live allocator handles. la
                    // absorbs the remainder so K and therefore the
                    // negative-query contract are unchanged.
                    //
                    // It also sizes the WIDEN BUDGET correctly, which is why L0 kept
                    // running out. Widening does bsp+1/la-1, so K is INVARIANT under it:
                    // it buys slots by spending fingerprint, and cannot raise K at all.
                    // A level born at bsp_0 needing bsp_t must fund (bsp_t - bsp_0)
                    // widens out of la. With la from K_target, la_0 = K - bsp_0 is
                    // exactly that many bits plus the steady-state remainder, by
                    // construction. With a fixed config la (8), L0 needed 9 widens to
                    // climb 14 -> 23 against an 8-bit budget, spent all of it, and sat
                    // at wmin=0 with 18 of 28 values carrying NO fingerprint.
                    protected_k = level_k_target;
                    la_t = level_k_target - bsp_t;
                    if (la_t < la_floor) la_t = la_floor;
                    if (la_t > la_ceil)  la_t = la_ceil;
                }
                if (bsp_t < bsp_min) bsp_t = bsp_min;
                if (bsp_t > 60) bsp_t = 60;
                if (bsp_t + la_t > 64) bsp_t = 64 - la_t;   // physical hash budget

                // DEBT-BLOCKED WAIT: when the widen is blocked by regeneration
                // debt and compaction is still running, do NOT spend la to
                // compensate yet — debt is repaid BY compaction
                // (NotifyBucketCreated replenishes widths), so this is the one
                // case where waiting is waiting for the actual resource.
                // Without this, interleaved early migrations at small scale
                // burned la against debt that the run's remaining compactions
                // never repaid, leaving at-rest FPR ~2 points over target
                // (measured 12.1% vs 10% at 5M; 20M+ unaffected). Marked
                // unsettled so drains wait it out; compaction quiescing breaks
                // the wait unconditionally — no cycle, since compaction never
                // waits on migrations anymore.
                if (bsp_t > static_cast<int>(bsp_cur) && !can_widen &&
                    level_load_compaction_ok_ && !level_load_compaction_ok_()) {
                    governor_pass_unsettled = true;
                    continue;
                }
                // REACHABLE target: WidenLevelBitspace no-ops while any value
                // width is 0 (regeneration debt; only future compaction
                // replenishes widths). Targeting an unreachable bsp would leave
                // the level permanently "needing" a migration that can never run
                // (settled never flips; drains ride their caps). So aim at the
                // bsp reachable NOW, and hold the FPR contract by recomputing la
                // against it: K = bsp_eff + la. When debt replenishes, widen
                // unblocks and the governor re-targets on its own cadence.
                int bsp_eff = bsp_t;
                if (bsp_t > static_cast<int>(bsp_cur)) {
                    if (!can_widen) {
                        bsp_eff = static_cast<int>(bsp_cur);
                    } else {
                        // One staging table can promote every currently
                        // witnessed quotient bit in one parent walk. Never
                        // jump beyond the weakest live value width.
                        bsp_eff = std::min<int>(
                            bsp_eff,
                            static_cast<int>(bsp_cur) +
                                static_cast<int>(widen_budget));
                    }
                }
                // la is NOT recomputed against bsp_eff. It is the constant log2(f/p) from
                // above, so clamping bsp for reachability no longer drags la with it --
                // ...but that reasoning belonged to the OLD la = log2(f/p) form, where la
                // was a constant of (f,p) and had nothing to do with bsp. Now that
                // la = K_target - bsp, sizing la against an UNREACHABLE bsp_t breaks the
                // FPR contract outright: the level ends up with bsp_cur and an la chosen
                // for bsp_t, so K = bsp_cur + la < K_target. MEASURED (widengate.log):
                // L1 stuck at bsp21 with la5 -> K=26 against a target of 30, fill 6.66,
                // and wasted probes 0.1968-0.2417 -- matching the field-width prediction
                // exactly, i.e. the filter was honestly that weak.
                //
                // So recompute la against the bsp ACTUALLY IN FORCE. When slots cannot
                // grow, the contract is held by spending PER-ENTRY BITS instead, which is
                // the correct direction: bsp buys slots (memory in the chunk table), la
                // buys discrimination, and the FPR-vs-memory guarantee is what the map
                // exists to keep. K = bsp_eff + la = K_target at all times, reachable or
                // not, and la falls back on its own once a widen unblocks.
                if (level_k_target > 0) {
                    // Preserve the same floor used above.  Reverting to the
                    // bare global target here discarded transfer/birth K and
                    // irreversibly truncated live generations (observed:
                    // freshly born K=25 bottom became K=23 before its first
                    // fold).  Reachability changes only the bsp/la split.
                    la_t = protected_k - bsp_eff;
                    if (la_t > la_ceil) la_t = la_ceil;
                }
                if (bsp_eff + la_t > 64) la_t = 64 - bsp_eff;
                if (la_t < la_floor) la_t = la_floor;

                // Settled tracking: does this level still need a migration it can
                // actually perform? Computed BEFORE debounce/gate/cooldown, so a
                // needed-but-deferred migration reads as unsettled — the drain can
                // then wait for the governor to actually finish instead of
                // freezing a half-converged layout.
                const bool level_needs =
                    (static_cast<int>(bsp_cur) < bsp_eff) ||
                    (static_cast<int>(bsp_cur) > bsp_eff && c >= 2) ||
                    (level_k_target > 0 && static_cast<int>(la_cur) != la_t);
                if (level_needs) governor_pass_unsettled = true;

                // Debounce on the (bsp,la) target pair.
                const int target_key = bsp_eff * 1000 + la_t;
                if (target_key == governor_prev_target_[level_index]) {
                    governor_stable_[level_index]++;
                } else {
                    governor_prev_target_[level_index] = target_key;
                    governor_stable_[level_index] = 1;
                }
                const int kGovernorStable = 3;
                if (governor_stable_[level_index] < kGovernorStable) continue;
                // COMPACTION-HEADROOM, now a SOFT priority (interleaving):
                // Compact() no longer waits for mig==null (its ops are
                // redirect-aware), so the historical thrash-starvation loop —
                // migration stalls compaction, backlog grows, N moves,
                // re-migrate forever — cannot form: compaction proceeds THROUGH
                // migrations. We still prefer quiet windows (migration and
                // compaction compete for cores), but once the target has held
                // for kGovernorForcePolls the migration proceeds under load —
                // neither side can starve the other indefinitely.
                const int kGovernorForcePolls = 20;  // ~1s at 50ms poll
                if (level_load_compaction_ok_ && !level_load_compaction_ok_()) {
                    // BURST-STABLE SIZING (author directive: levels hold size
                    // through compaction cycles; narrow overshoot beats width
                    // debt). Every widen instantly decrements EVERY live
                    // value's lookahead width in the level, and each width
                    // repays only when its bucket retires through a merge —
                    // so widen-rate x repayment-latency set the under-write
                    // FPR debt, which scaled with throughput to 17.1% vs the
                    // 10% contract (band was 7.3-12.2%). Under active
                    // compaction, defer REACTIVE migrations while fill stays
                    // in band: widen only past 1.5x target fill (linear
                    // run-length cost, bounded by the band), narrow only
                    // under target/2.25 (kills the drain sawtooth, e.g. L1
                    // bsp 25<->21). Out-of-band keeps the old ~1s force.
                    // Target fill is the cost model's continuous optimum.
                    const double fill_cur =
                        static_cast<double>(n) /
                        static_cast<double>(1ULL << bsp_cur);
                    const double tgt = kMemoryOptimalFill;
                    const bool widen_pending = bsp_t > static_cast<int>(bsp_cur);
                    const bool narrow_pending = bsp_t < static_cast<int>(bsp_cur);
                    if (widen_pending && fill_cur < tgt * 1.5) continue;
                    if (narrow_pending && fill_cur > tgt / 2.25) continue;
                    if (governor_stable_[level_index] < kGovernorForcePolls)
                        continue;
                }
                const int kMigrateCooldown = 8;  // ~0.4s at 50ms poll
                if (governor_poll_ - governor_last_migrate_[level_index] < kMigrateCooldown)
                    continue;

                // FULL-CONVERGENCE EPISODE: drive this level all the way to
                // (bsp_t, la_t) in this one poll — bsp first (each +1/-1 step is
                // the proven widen/narrow migration; narrow re-checks its
                // chunkCount>=2 floor under the lock), then the la repack. The
                // previous one-actuator-per-poll chain with a cooldown BETWEEN the
                // steps of a single decision let a run boundary cut convergence in
                // half: at 20M the bottom level is born by the drain-end compaction
                // cascade, the narrow fired, and the la repack starved behind the
                // cooldown -> la stranded at 9 vs target 3 (~6 b/k). The cooldown's
                // job is to prevent re-triggering thrash between DECISIONS, not to
                // split one decision, so it now applies only across episodes.
                bool migrated = false;
                int widen_steps = 0;
                int narrow_steps = 0;
                bool rela_changed = false;
                const auto governor_action_start =
                    std::chrono::steady_clock::now();
                try {
                    for (int b = static_cast<int>(bsp_cur); b < bsp_eff; b++) {
                        // Publish one redirect-aware multi-bit split and
                        // return. The worker drains each parent exactly once
                        // under shared route access; migration namespaces are
                        // never layered.
                        if (!WidenLevelBitspace(
                                level_index, /*blocking=*/false,
                                /*lazy_regeneration_widen=*/true,
                                /*regeneration_keff_target=*/0,
                                /*full_hash_regeneration=*/false,
                                /*quotient_bsp_target=*/
                                    static_cast<uint32_t>(bsp_eff))) {
                            break;
                        }
                        migrated = true;
                        widen_steps += bsp_eff - static_cast<int>(bsp_cur);
                        break;
                    }
                    for (int b = static_cast<int>(bsp_cur); b > bsp_eff && c >= 2; b--) {
                        if (!NarrowLevelBitspace(level_index)) break;
                        migrated = true;
                        ++narrow_steps;
                        // One published namespace at a time. Drain its pairs
                        // before the next poll chooses another quotient bit.
                        break;
                    }
                    if (level_k_target > 0) {
                        uint32_t bsp_now, la_now;
                        {
                            RcuReadGuard rcu;
                            const Layout& lay2 = *rcu_dereference(layout_);
                            bsp_now = level_index < lay2.levels.size()
                                ? lay2.levels[level_index].cfg.bitSpacePower : bsp_cur;
                            la_now = level_index < lay2.levels.size()
                                ? lay2.levels[level_index].cfg.lookaheadBits : la_cur;
                        }
                        // A widen/narrow attempt may legitimately no-op after
                        // rechecking writers, debt, or the chunk floor. Never
                        // apply lookahead computed for geometry that did not
                        // commit: doing so makes the level's hash output space
                        // diverge from global K until a later poll.
                        const uint32_t la_for_actual = static_cast<uint32_t>(
                            std::clamp(level_k_target - static_cast<int>(bsp_now),
                                       la_floor, la_ceil));
                        if (la_now != la_for_actual) {
                            rela_changed = RelaLevelBitspace(
                                level_index, la_for_actual,
                                /*blocking=*/false);
                            migrated |= rela_changed;
                        }
                    }
                } catch (const IoShutdownError&) {
                    throw; // terminal routing state must reach the joined worker boundary
                } catch (const std::exception& e) {
                    LogDiagnostic(axiom::LogLevel::Info, "routing", [&](std::ostream& log) {
                        log << "TRLMap::governor step: " << e.what() << std::endl;
                    });
                }
                if (migrated) {
                    governor_last_migrate_[level_index] = governor_poll_;
                    uint32_t bsp_after = bsp_cur;
                    uint32_t la_after = la_cur;
                    {
                        RcuReadGuard rcu;
                        const Layout& lay_after = *rcu_dereference(layout_);
                        if (level_index < lay_after.levels.size()) {
                            bsp_after =
                                lay_after.levels[level_index].cfg.bitSpacePower;
                            la_after =
                                lay_after.levels[level_index].cfg.lookaheadBits;
                        }
                    }
                    const auto duration_ms =
                        std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() -
                            governor_action_start).count();
                    const bool compaction_quiescent =
                        !level_load_compaction_ok_ ||
                        level_load_compaction_ok_();
                    RecordTrlEvent(DebugFlightKind::kTrlGovernorAction,
                        {level_index, n, bsp_cur, la_cur,
                         static_cast<uint64_t>(bsp_eff),
                         static_cast<uint64_t>(la_t),
                         static_cast<uint64_t>(level_k_target), bsp_after,
                         la_after, static_cast<uint64_t>(widen_steps),
                         static_cast<uint64_t>(narrow_steps),
                         rela_changed ? 1u : 0u,
                         static_cast<uint64_t>(duration_ms),
                         compaction_quiescent ? 1u : 0u});
                    LogDiagnostic(LogLevel::Info, "routing", [&](std::ostream& log) {
                        log << "[trl-governor-action] ";
                        log << "level=" << level_index
                               << " entries=" << n
                               << " from=" << bsp_cur << '/' << la_cur
                               << " target=" << bsp_eff << '/' << la_t
                               << " k_target=" << level_k_target
                               << " to=" << bsp_after << '/' << la_after
                               << " widen_steps=" << widen_steps
                               << " narrow_steps=" << narrow_steps
                               << " rela=" << (rela_changed ? 1 : 0)
                               << " duration_ms=" << duration_ms
                               << " compaction_quiescent="
                               << (compaction_quiescent ? 1 : 0);
                        log << std::endl;
                    });
                }
                continue;
            }

            // Empty level (incl. a detached 4e spare): nothing to size. Widen
            // needs n>0 anyway, but NARROW would otherwise fire on avg==0 and
            // rebuild a slot that has no storage and no reason to change --
            // its next activation replenishes it fresh.
            if (n == 0) continue;
            const double slots_d = static_cast<double>(c) * static_cast<double>(kTrlSlotsPerChunk);
            bool should_widen = false;
            if (param <= 1.0) {
                const double avg = static_cast<double>(n) / static_cast<double>(c);
                const double threshold = param * static_cast<double>(kTrlSlotsPerChunk);
                should_widen = avg > threshold;
            } else {
                const double bits_per_slot =
                    slots_d > 0.0 ? static_cast<double>(n) * static_cast<double>(bpe) / slots_d : 0.0;
                should_widen = bits_per_slot > param;
            }
            if (should_widen) {
                try {
                    WidenLevelBitspace(level_index);
                } catch (const IoShutdownError&) {
                    throw;
                } catch (const std::exception& e) {
                    LogDiagnostic(axiom::LogLevel::Info, "routing", [&](std::ostream& log) {
                        log << "TRLMap::WidenLevelBitspace: " << e.what() << std::endl;
                    });
                }
                continue;
            }
            // Narrow when fill drops below the narrow fraction (avg entries per
            // slot). The narrow threshold sits strictly below the widen fill
            // ratio, and narrowing halves the slot count (doubling fill), so a
            // level lands inside the dead band and cannot oscillate. Requires
            // >= 2 chunks (NarrowLevelBitspace re-checks under the lock).
            if (level_load_narrow_threshold_ > 0.0 && c >= 2) {
                const double avg = static_cast<double>(n) / static_cast<double>(c);
                const double narrow_thresh =
                    level_load_narrow_threshold_ * static_cast<double>(kTrlSlotsPerChunk);
                if (avg < narrow_thresh) {
                    try {
                        NarrowLevelBitspace(level_index);
                    } catch (const IoShutdownError&) {
                        throw;
                    } catch (const std::exception& e) {
                        LogDiagnostic(axiom::LogLevel::Info, "routing", [&](std::ostream& log) {
                            log << "TRLMap::NarrowLevelBitspace: " << e.what() << std::endl;
                        });
                    }
                }
            }
        }
        // Publish governor settledness for this pass (governor mode only): true
        // iff no level needed an actionable migration. Drains poll this so they
        // wait out in-flight convergence instead of freezing mid-episode.
        if (level_load_governor_fpr_ > 0.0)
            governor_settled_.store(!governor_pass_unsettled, std::memory_order_relaxed);
    }
}

void TRLMap::StartLevelLoadWorkers(double widen_load_threshold, std::chrono::milliseconds poll_period,
                                   double narrow_fill_threshold, double governor_fpr,
                                   std::function<bool()> compaction_ok,
                                   std::function<void()> terminal_failure) {
    StopLevelLoadWorkers();
    {
        RcuReadGuard rcu;
        if (rcu_dereference(layout_)->levels.empty()) return;
    }
    level_load_widen_threshold_ = widen_load_threshold;
    level_load_narrow_threshold_ = narrow_fill_threshold;
    level_load_governor_fpr_ = governor_fpr;
    level_load_compaction_ok_ = std::move(compaction_ok);
    level_load_terminal_failure_ = std::move(terminal_failure);
    governor_prev_target_.clear();
    governor_stable_.clear();
    governor_rela_deferrals_.store(0, std::memory_order_relaxed);
    governor_transition_deferrals_.store(0, std::memory_order_relaxed);
    // Governor mode starts unsettled (nothing verified yet); the first full pass
    // publishes the real state. Non-governor runs stay settled.
    governor_settled_.store(governor_fpr <= 0.0, std::memory_order_relaxed);
    level_load_poll_period_ = poll_period;
    level_load_stop_.store(false, std::memory_order_relaxed);
    level_load_thread_ = std::thread([this]() {
        DiagnosticScope diagnostic_scope(diagnostics_.context());
        pthread_setname_np(pthread_self(), "axiom-lvload");
        NameCurrentThreadStack();
        try {
            LevelLoadWorkerMain();
        } catch (const IoShutdownError& error) {
            // All operation-local chunk/RCU owners have unwound. Retain the
            // current routing authority for terminal cleanup; never continue
            // geometry decisions after a terminal failure.
            if (io_retry_owner_) {
                io_retry_owner_->BeginFailure(error.code().value());
            }
            governor_settled_.store(false, std::memory_order_relaxed);
            level_load_stop_.store(true, std::memory_order_release);
            if (level_load_terminal_failure_) level_load_terminal_failure_();
            LogDiagnostic(LogLevel::Error, "routing", [&](std::ostream& log) {
                log << "TRLMap governor stopped after terminal failure: "
                    << error.what() << '\n';
            });
        }
    });
}

std::vector<uint16_t> TRLMap::Get(const uint8_t* key, size_t keyLen) {
    return GetByHash(HashKey(key, keyLen));
}

void TRLMap::GetInto(const uint8_t* key, size_t keyLen, ReadCandidates& result) {
    GetByHashInto(HashKey(key, keyLen), result);
}

std::string TRLMap::DebugScanChunkForHash(uint64_t hash) {
    std::ostringstream out;
    RcuReadGuard rcu;
    const Layout& lay = *rcu_dereference(layout_);
    for (uint32_t li = 0; li < lay.levels.size(); ++li) {
        const LevelState& st = lay.levels[li];
        const uint8_t bsp = st.cfg.bitSpacePower;
        const uint8_t laBits = st.cfg.lookaheadBits;
        const uint8_t vBits = st.cfg.valueBits;
        const uint32_t bpe = st.bitsPerEntry;
        const uint64_t local = (bsp == 0) ? 0 : (hash >> (64 - bsp));
        const uint64_t slot = st.baseSlot + local;
        const uint64_t cidx = TrlSlotChunkIndex(slot);
        const uint64_t want_off = TrlSlotBitOffsetInChunk(slot);
        const uint64_t la_q = ExtractLookahead(hash, bsp, laBits, lookaheadConsumed_);
        LockLayoutChunk(lay, cidx);
        Chunk* ch = LoadLayoutChunk(lay, cidx);
        if (ch == nullptr) {
            // Detached (released spare) level: nothing to scan. MUST unlock --
            // the old `continue` leaked this chunk's lock, and with 4f's
            // routinely-detached halves that wedges every later access to it.
            UnlockLayoutChunk(lay, cidx);
            out << " L" << li << "(detached)";
            continue;
        }
        const uint32_t ec = ch->elementCount;
        out << " L" << li << "(chunk=" << cidx << " slotoff=" << want_off
            << " ec=" << ec << " laq=" << la_q
            << " bmap=" << (((ch->bitmap[want_off / 8] >> (want_off % 8)) & 1) != 0) << "):[";
        if (ec > 0 && ch->entries_handle != 0) {
            const uint8_t* src = PinEntries(ch->entries_handle);
            if (src != nullptr) {
                uint32_t entry_idx = 0;
                for (uint64_t bit = 0; bit < kTrlSlotsPerChunk && entry_idx < ec; ++bit) {
                    if ((ch->bitmap[bit / 8] & (1U << (bit % 8))) == 0) continue;
                    while (entry_idx < ec) {
                        const size_t ebo = static_cast<size_t>(entry_idx) * bpe;
                        const uint64_t cont = UnpackBits(src, ebo, 1);
                        const uint64_t ela = UnpackBits(src, ebo + 1, laBits);
                        const uint64_t evl = UnpackBits(src, ebo + 1 + laBits, vBits);
                        const uint8_t w = st.value_widths[static_cast<size_t>(evl)];
                        const bool la_match =
                            (laBits == 0 || w == 0) ? true
                                                    : (ela == (la_q >> (laBits - w)));
                        if (la_match || bit == want_off) {
                            // Home-run entries print unconditionally (even
                            // la-mismatched) so a corrupted-in-place entry is
                            // distinguishable from a cleanly absent one.
                            out << " {slot=" << bit << " idx=" << entry_idx
                                << " cont=" << cont
                                << " la=" << ela << " w=" << static_cast<int>(w)
                                << " v=" << (st.cfg.valueMin + evl)
                                << (bit == want_off
                                        ? (la_match ? " HOME" : " HOME-NOLA")
                                        : " ELSEWHERE") << "}";
                        }
                        entry_idx++;
                        if (cont == 1) break;
                    }
                }
            }
            ReleaseEntries(ch->entries_handle);
        }
        out << " ]";
        UnlockLayoutChunk(lay, cidx);
    }
    return out.str();
}

std::string TRLMap::DebugRecentEvents() const {
    return g_trl_flight.Snapshot("trl-flight");
}

std::vector<uint16_t> TRLMap::GetByHash(uint64_t hash) {
    return GetByHashInLevel(hash, kAllLevels);
}

std::vector<uint16_t> TRLMap::GetByHashInLevel(uint64_t hash, uint32_t onlyLevel) {
    RcuReadGuard rcu;
    std::vector<uint16_t> result;
    GetByHashInLayoutInto(*rcu_dereference(layout_), hash, onlyLevel, result);
    return result;
}

void TRLMap::GetByHashInto(uint64_t hash, ReadCandidates& result, uint32_t onlyLevel) {
    RcuReadGuard rcu;
    GetByHashInLayoutInto(*rcu_dereference(layout_), hash, onlyLevel, result);
}

void TRLMap::GetBatch(const Slice* keys, size_t count, std::vector<uint16_t>* results) {
    // One immutable layout and one RCU section for the bounded reader batch.
    // Chunk authority is still checked under its existing migration lock.
    RcuReadGuard rcu;
    const Layout& layout = *rcu_dereference(layout_);
    for (size_t i = 0; i < count; ++i)
        GetByHashInLayoutInto(layout, HashKey(
            reinterpret_cast<const uint8_t*>(keys[i].data()), keys[i].size()), kAllLevels, results[i]);
}

[[noreturn]] void TRLMap::FailReadInvariant(const char* site) const {
    DiagnosticScope diagnostic_scope(diagnostics_.context());
    FailInvariant(site, io_retry_owner_);
}

template<class Candidates>
void TRLMap::GetByHashInLayoutInto(const Layout& lay, uint64_t hash, uint32_t onlyLevel,
                                   Candidates& result) {
    result.clear();

    auto scan_level = [&](uint32_t li) {
        if (lay.levels[li].cfg.read_suppressed) return;
        // Empty level: nothing to find, and (arch v2 4e) a RELEASED spare
        // slot has no chunk segments to touch. Safe at publication
        // boundaries: a run only becomes readable after its PutHashBatch
        // returned, by which point every section's count is in (acquire
        // pairs with the insert side's post-emit add).
        // STRUCTURAL emptiness only. The packed-entry counter is ADVISORY on
        // this path: inserts add AFTER writing their bytes and eager
        // supersession's drains decrement MID-merge, so a transient zero (or
        // drift) here skipped a level whose chunks held live routes — reads
        // returned cands=[] while the debug scanner (no such check) showed the
        // entries at HOME. The detached-segment check below (:4233) is the
        // structural gate and stays; an attached-but-empty level costs one
        // chunk lock + bitmap test, which the miss class does not justify
        // avoiding.
        const auto& st_live = lay.levels[li];
        const uint8_t bsp_old = st_live.cfg.bitSpacePower;
        const uint64_t localSlotOld = (bsp_old == 0) ? 0 : (hash >> (64 - bsp_old));
        const uint64_t slotOld = st_live.baseSlot + localSlotOld;
        const uint64_t chunkIdxOld = TrlSlotChunkIndex(slotOld);

        const MigrationState* mig = MigrationForLevel(lay, li);
        bool use_staging_chunk = MigrationTracks(lay, mig, chunkIdxOld) &&
                                 MigrationAuthority(lay, mig, chunkIdxOld) == 0;

        ChunkReadLock chunk_lock;
        if (!use_staging_chunk) {
            // Preserve LockLayoutChunk's exact global-chunk selection; retain
            // that array/index in the guard even if migration redirects below.
            const auto& lock_level = lay.levels[LevelForChunkIdxStatic(lay.levels, chunkIdxOld)];
            chunk_lock.Lock(lock_level.storage->lock_bitmap, chunkIdxOld - lock_level.baseChunk);
            // The migration loop flips valid 1→0 under this same chunk lock;
            // recheck once now that we hold it. Monotonic, so no loop.
            if (MigrationTracks(lay, mig, chunkIdxOld) &&
                MigrationAuthority(lay, mig, chunkIdxOld) == 0) {
                chunk_lock.Reset();
                use_staging_chunk = true;
            }
        }

        uint64_t chunkIdx;
        uint64_t slot;
        const LevelState* stPtr;
        Chunk** chunk_segs;
        std::atomic<uint8_t>* lock_table;
        uint64_t physicalChunkIdx;
        if (use_staging_chunk) {
            const LevelState& st_st = mig->staging_levels[li];
            const uint8_t bspN = st_st.cfg.bitSpacePower;
            const uint64_t localNew = (bspN == 0) ? 0 : (hash >> (64 - bspN));
            slot = st_st.baseSlot + localNew;
            chunkIdx = TrlSlotChunkIndex(slot);
            stPtr = &st_st;
            chunk_segs = st_st.storage->chunk_segs;
            lock_table = st_st.storage->lock_bitmap;
            physicalChunkIdx = chunkIdx - st_st.baseChunk;
            chunk_lock.Lock(lock_table, physicalChunkIdx);
        } else {
            slot = slotOld;
            chunkIdx = chunkIdxOld;
            stPtr = &lay.levels[li];
            chunk_segs = stPtr->storage->chunk_segs;
            lock_table = stPtr->storage->lock_bitmap;
            physicalChunkIdx = chunkIdx - stPtr->baseChunk;
        }

        // Released spare slot (arch v2 4e): no storage attached == empty.
        Chunk* chunk = LoadChunkAt(chunk_segs, physicalChunkIdx);
        if (chunk == nullptr) {
            return;
        }

        const auto& st = *stPtr;
        const uint8_t bsp = st.cfg.bitSpacePower;
        const uint8_t laBits = st.cfg.lookaheadBits;
        const uint8_t vBits = st.cfg.valueBits;
        const uint32_t bitsPerEntry = st.bitsPerEntry;
        const uint64_t bitOffset = TrlSlotBitOffsetInChunk(slot);
        const uint64_t lookahead = ExtractLookahead(hash, bsp, laBits, lookaheadConsumed_);

        const uint64_t slotByte = bitOffset / 8;
        const uint64_t slotBit = bitOffset % 8;
        const bool bitmapSet = (chunk->bitmap[slotByte] & (1U << slotBit)) != 0;
        if (!bitmapSet) {
            return;
        }

        EntriesPin entries(chunk->entries_handle);
        const uint8_t* targetArray = entries.ptr;
        const uint32_t elementCount = chunk->elementCount;
        if (targetArray == nullptr || elementCount == 0) {
            FailReadInvariant("trl-read-occupied-slot-without-entries");
        }

        // Bitmap rank identifies the preceding occupied slots; the whole-chunk
        // count (one run per occupied slot) lets the select start from the
        // nearer end. Word popcounts over the 2-line bitmap replace the
        // per-byte loop.
        static_assert(kTrlChunkBitmapBytes % 8 == 0);
        uint32_t slotCount = 0;
        uint32_t occupied = 0;
        {
            const uint64_t slot_word = bitOffset / 64;
            const uint64_t below = (UINT64_C(1) << (bitOffset % 64)) - 1u;
            for (uint64_t w = 0; w < kTrlChunkBitmapBytes / 8; ++w) {
                uint64_t bits;
                std::memcpy(&bits, chunk->bitmap.data() + w * 8, sizeof(bits));
#if !(defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__)
                bits = __builtin_bswap64(bits);
#endif
                const auto count = static_cast<uint32_t>(__builtin_popcountll(bits));
                occupied += count;
                if (w < slot_word) slotCount += count;
                else if (w == slot_word)
                    slotCount += static_cast<uint32_t>(__builtin_popcountll(bits & below));
            }
        }
        const uint32_t run_start = detail::FindPackedRouteRunEndNearest(
            targetArray, elementCount, bitsPerEntry, slotCount, occupied,
            st.continuationBitMask.data(), st.continuationBitMask.size());
        // A set bitmap bit promises a nonempty run. A missing predecessor
        // boundary must not become a false negative for a committed route.
        if (run_start >= elementCount)
            FailReadInvariant("trl-read-missing-packed-run");
#ifdef AXIOM_TRL_NEAREST_VERIFY
        if (run_start != detail::FindPackedRouteRunEnd(
                targetArray, elementCount, bitsPerEntry, slotCount,
                st.continuationBitMask.data(), st.continuationBitMask.size())) {
            LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
                axiom::DiagnosticPrintf(log, "[trl-nearest-verify] mismatch slot=%llu rank=%u occupied=%u elements=%u\n",
                             static_cast<unsigned long long>(bitOffset), slotCount, occupied, elementCount);
            });
            FailReadInvariant("trl-read-nearest-run-mismatch");
        }
#endif

        auto scan_run = [&](uint32_t startIdx) {
            for (uint32_t j = startIdx; j < elementCount; j++) {
                const size_t jEntryBitOffset = static_cast<size_t>(j) * bitsPerEntry;
                const size_t jByteIdx = jEntryBitOffset / 8;
                const size_t jBitIdx = jEntryBitOffset % 8;
                const uint8_t jContinuation = (targetArray[jByteIdx] >> jBitIdx) & 1;
                const size_t lookaheadBitOffset = jEntryBitOffset + 1;
                const uint64_t entryLookahead = UnpackBits(targetArray, lookaheadBitOffset, laBits);
                // Per-value valid width: an entry of width w stores the top w
                // query lookahead bits, right-aligned (see LevelState::value_widths).
                const uint64_t entryValueLocal = UnpackBits(
                    targetArray, lookaheadBitOffset + laBits, vBits);
                if (entryValueLocal >= st.value_widths.size())
                    FailReadInvariant("trl-read-value-out-of-range");
                const uint8_t w = st.value_widths[static_cast<size_t>(entryValueLocal)];
                if (LaMatches(entryLookahead, lookahead, laBits, w, st.cfg.alt_width,
                              st.cfg.alt_width_active)) {
                    const uint64_t entryValue = static_cast<uint64_t>(st.cfg.valueMin) + entryValueLocal;
                    // Low-ID policy is evaluated only by the final atomic
                    // filter. An old layout (including migration staging) may
                    // retain its initial mask after this output was enabled.
                    if (entryValue < kTrlMaxValueId || entryValueLocal >= 64 ||
                        (st.cfg.read_suppressed_values &
                         (uint64_t{1} << entryValueLocal)) == 0)
                        result.push_back(static_cast<uint16_t>(entryValue));
                }
                if (jContinuation == 1) break;
            }
        };

        scan_run(run_start);
    };

    // DELTA FIRST. Routes waiting in the insert delta are NEWER than anything in
    // any level (they have not been folded yet), and Database::Get probes
    // candidates in recency order and stops at the first hit -- so a delta route
    // appended AFTER level routes would be probed too late and could serve a
    // stale version. Order here is a correctness property, not an optimisation.
    // Only for the newest-level request (or the eager all-levels call), so a
    // caller descending level by level does not re-add them at every level.
    if (delta_cap_ != 0 && (onlyLevel == kAllLevels || onlyLevel == 0)) {
        DeltaShard& sh = delta_[DeltaShardFor(hash)];
        std::lock_guard<std::mutex> lk(sh.mu);
        auto it = sh.map.find(hash);
        if (it != sh.map.end())
            result.insert(result.end(), it->second.begin(), it->second.end());
    }
    if (!multi_level_enabled_) {
        if (onlyLevel == kAllLevels || onlyLevel == 0) scan_level(0);
    } else if (onlyLevel != kAllLevels) {
        // Single level: the whole point -- do not touch the others.
        if (onlyLevel < static_cast<uint32_t>(lay.levels.size())) scan_level(onlyLevel);
    } else {
        for (uint32_t li = 0; li < static_cast<uint32_t>(lay.levels.size()); li++) scan_level(li);
    }
    // Do not move this check into individual level scans. A reader may scan
    // an already-installed destination while it is hidden, then observe a
    // removed source. Enable precedes that removal; the source chunk's
    // release/acquire lock (or detached segment publication) makes it visible
    // to this final load. An old cfg mask here would create a false negative.
    // Physical source retirement is separately protected by the Database's
    // resolver-lifetime boundary and per-run leases, not by this atomic gate.
    result.erase(std::remove_if(result.begin(), result.end(), [this](uint16_t value) {
        if (value >= kTrlMaxValueId) return false;
        const uint64_t word = read_suppressed_value_words_[value >> 6].load(
            std::memory_order_acquire);
        return (word & (uint64_t{1} << (value & 63u))) != 0;
    }), result.end());
}

uint32_t TRLMap::LevelCount() const {
    RcuReadGuard rcu;
    const Layout& lay = *rcu_dereference(layout_);
    return multi_level_enabled_ ? static_cast<uint32_t>(lay.levels.size()) : 1u;
}

TRLMap::ChunkContinuationStats TRLMap::GetChunkContinuationStats(uint64_t chunkIdx) {
    TRLMap::ChunkContinuationStats st;
    st.chunkIdx = chunkIdx;

    RcuReadGuard rcu;
    const Layout& lay = *rcu_dereference(layout_);
    if (chunkIdx >= lay.num_chunks) return st;
    LockLayoutChunk(lay, chunkIdx);
    const Chunk* chunk = LoadLayoutChunk(lay, chunkIdx);
    // Retain the one atomic segment load. Rechecking attachment and then using
    // ChunkAt would reload across a concurrent RCU detach.
    if (chunk == nullptr) {
        UnlockLayoutChunk(lay, chunkIdx);
        return st;
    }
    st.entryCount = chunk->elementCount;

    // Chunk-local bitmap: kTrlSlotsPerChunk bits => kTrlChunkBitmapBytes bytes.
    for (uint64_t i = 0; i < kTrlChunkBitmapBytes; i++) {
        st.nonEmptySlots += static_cast<uint32_t>(PopCount8(chunk->bitmap[static_cast<size_t>(i)]));
    }

    // continuation_bit is the first bit of each packed entry.
    const uint32_t li = LevelForChunkIdx(lay.levels, chunkIdx);
    const uint32_t bitsPerEntry = lay.levels.empty() ? 0 : lay.levels[li].bitsPerEntry;
    if (st.entryCount > 0 && chunk->entries_handle != 0) {
        uint8_t* ep = PinEntries(chunk->entries_handle);
        for (uint32_t i = 0; i < st.entryCount; i++) {
            const size_t entryBitOffset = static_cast<size_t>(i) * bitsPerEntry;
            const size_t byteIdx = entryBitOffset / 8;
            const size_t bitIdx = entryBitOffset % 8;
            const uint8_t cont = static_cast<uint8_t>((ep[byteIdx] >> bitIdx) & 1U);
            st.continuationOnes += cont;
        }
        ReleaseEntries(chunk->entries_handle);
    }

    st.continuationZeros = st.entryCount - st.continuationOnes;
    st.continuationOnesMatchesNonEmptySlots =
        (st.entryCount == 0) ? true : (st.continuationOnes == st.nonEmptySlots);

    if (st.entryCount > 0) {
        st.p1 = static_cast<double>(st.continuationOnes) / static_cast<double>(st.entryCount);
        if (st.nonEmptySlots > 0) {
            st.avgEntriesPerNonEmptySlot =
                static_cast<double>(st.entryCount) / static_cast<double>(st.nonEmptySlots);
        }
        st.binaryEntropyBitsPerEntry = H2(st.p1);
    }

    UnlockLayoutChunk(lay, chunkIdx);
    return st;
}

std::vector<TRLMap::ChunkContinuationStats> TRLMap::GetAllChunksContinuationStats() {
    std::vector<ChunkContinuationStats> out;
    size_t n;
    {
        RcuReadGuard rcu;
        n = rcu_dereference(layout_)->num_chunks;
    }
    out.reserve(n);
    for (uint64_t ci = 0; ci < n; ci++) {
        out.push_back(GetChunkContinuationStats(ci));
    }
    return out;
}

std::vector<uint32_t> TRLMap::GetChunkContinuationPositions(uint64_t chunkIdx, bool contIsOne) {
    std::vector<uint32_t> positions;
    RcuReadGuard rcu;
    const Layout& lay = *rcu_dereference(layout_);
    if (chunkIdx >= lay.num_chunks) return positions;
    LockLayoutChunk(lay, chunkIdx);
    const Chunk* chunk = LoadLayoutChunk(lay, chunkIdx);
    if (chunk == nullptr) {
        UnlockLayoutChunk(lay, chunkIdx);
        return positions;
    }
    const uint32_t entryCount = chunk->elementCount;
    const uint32_t li = LevelForChunkIdx(lay.levels, chunkIdx);
    const uint32_t bitsPerEntryLocal = lay.levels.empty() ? 0 : lay.levels[li].bitsPerEntry;

    if (entryCount > 0 && chunk->entries_handle != 0) {
        uint8_t* ep = PinEntries(chunk->entries_handle);
        positions.reserve(entryCount / 2);
        for (uint32_t i = 0; i < entryCount; i++) {
            const size_t entryBitOffset = static_cast<size_t>(i) * bitsPerEntryLocal;
            const size_t byteIdx = entryBitOffset / 8;
            const size_t bitIdx = entryBitOffset % 8;
            const uint8_t cont = static_cast<uint8_t>((ep[byteIdx] >> bitIdx) & 1U);
            if ((contIsOne && cont == 1U) || (!contIsOne && cont == 0U)) {
                positions.push_back(i);
            }
        }
        ReleaseEntries(chunk->entries_handle);
    }

    UnlockLayoutChunk(lay, chunkIdx);
    return positions;
}

void TRLMap::Put(const uint8_t* key, size_t keyLen, uint16_t value,
                 const std::string& sstable_id) {
    uint64_t hash = HashKey(key, keyLen);
    ObserveDistinctHashes(&hash, 1);
    // The Database persists routing through per-SST .trl witnesses and leaves
    // the legacy checkpoint worker disabled.  The standalone single-level API
    // still promises checkpoint/log recovery when explicitly enabled; retain
    // its WAL only in that mode so production compaction never pays or replays
    // this second persistence mechanism.
    InsertFromHash(hash, value, enable_checkpoint_worker_, sstable_id);
}

void TRLMap::PutHashBatch(uint64_t* hashes, size_t n, uint16_t value,
                          const std::string& sstable_id, bool replace,
                          bool append_to_run) {
    // Per-value live entry weight for the regeneration-debt diagnostic. Top of
    // the sole public insert, so the delta/fold split below cannot double-count
    // (DeltaFold re-plays through PutHashBatchDirect, not through here).
    if (n && value < kTrlMaxValueId)
        value_entries_[value].fetch_add(n, std::memory_order_relaxed);
    if (delta_cap_ == 0 || replace || append_to_run) {
        // Replace bypasses the insert delta: a deferred fold would re-play these hashes
        // AFTER the chunk was already rebuilt, re-inserting every key a second time.
        PutHashBatchDirect(hashes, n, value, sstable_id, replace, append_to_run);
        return;
    }
    ObserveDistinctHashes(hashes, n);
    // The SEGMENT append must stay synchronous -- TakeSstableSegment reads it to
    // build the .trl bytes for the sstable about to be written -- so only the
    // index insert is deferred.
    if (!sstable_id.empty()) AppendHashesToSegment(hashes, n, sstable_id);
    DeltaInsert(hashes, n, value);
    if (delta_entries_.load(std::memory_order_relaxed) >= delta_cap_) DeltaFold();
}

void TRLMap::PutHashBatchWidthFrozen(uint64_t* hashes, size_t n, uint16_t value) {
    if (n && value < kTrlMaxValueId)
        value_entries_[value].fetch_add(n, std::memory_order_relaxed);
    PutHashBatchDirect(hashes, n, value, std::string(), false, false,
                       false, true);
}

uint64_t TRLMap::PublishedRelocationScratchUpperBound(
    size_t output_count, size_t mask_bytes, bool stable_reuse_possible,
    bool packed_sources_only) {
    const uint64_t outputs = static_cast<uint64_t>(output_count);
    const uint64_t input_slots =
        mask_bytes > UINT64_MAX / 8u ? UINT64_MAX
                                     : static_cast<uint64_t>(mask_bytes) * 8u;
    if (mask_bytes > UINT64_MAX - sizeof(uint64_t) ||
        outputs > UINT64_MAX / (sizeof(uint64_t) + mask_bytes) ||
        (!packed_sources_only &&
         outputs > UINT64_MAX / (stable_reuse_possible ? 9u : 8u)) ||
        input_slots > UINT64_MAX / 24u)
        return UINT64_MAX;
    // Sorting is an in-place American-flag radix with a fixed-depth range
    // stack; it has no item-scaled second copy. The dense compaction insert
    // consumes that sorted stream directly and allocates no per-output routing
    // record or newcomer subset. Retirement likewise consumes the caller's
    // compact provenance bits directly. A stable action byte may coexist with
    // an 8-byte/output delta fallback vector, plus fixed-width arrays per input
    // slot for level routing and population accounting.
    const uint64_t radix = output_count > 1
        ? kPublishedRadixFixedScratchBytes : 0;
    const uint64_t direct_outputs = packed_sources_only
        ? outputs * static_cast<uint64_t>(stable_reuse_possible)
        : outputs * (stable_reuse_possible ? 9u : 8u);
    // Per-input level routing, exact source counts, and a reused dense list of
    // only the inputs routed to the physical level currently being scanned.
    const uint64_t direct_inputs = input_slots * 24u;
    if (direct_outputs > UINT64_MAX - direct_inputs) return UINT64_MAX;
    const uint64_t direct_mutation = direct_outputs + direct_inputs;
    return std::max(radix, direct_mutation);
}

uint64_t TRLMap::PublishedRelocationMapTransientUpperBound(
    unsigned domain_bits, uint64_t domain, uint16_t output_value,
    const std::vector<uint16_t>& input_values) {
    if (domain_bits >= 64 ||
        domain >= (uint64_t{1} << domain_bits)) {
        throw std::invalid_argument("published relocation domain is invalid");
    }

    auto domain_chunk_range = [&](const LevelState& level) {
        const unsigned prefix_bits =
            level.cfg.bitSpacePower > kTrlSlotsPerChunkLog2
                ? level.cfg.bitSpacePower - kTrlSlotsPerChunkLog2
                : 0u;
        if (domain_bits > prefix_bits ||
            level.chunkCount % (uint64_t{1} << domain_bits) != 0) {
            throw std::invalid_argument(
                "published relocation domain splits a route chunk");
        }
        const uint64_t per_domain =
            level.chunkCount >> domain_bits;
        return std::pair<uint64_t, uint64_t>{
            level.baseChunk + domain * per_domain,
            level.baseChunk + (domain + 1u) * per_domain};
    };

    auto freeze = AcquireSweepWidthFreeze();
    RcuReadGuard rcu;
    const Layout& lay = *rcu_dereference(layout_);
    if (lay.levels.empty()) return 0;

    std::vector<uint32_t> involved_levels;
    auto include_value = [&](uint16_t value) {
        const uint32_t level = LevelForValue(lay.levels, value);
        if (level >= lay.levels.size() ||
            value < lay.levels[level].cfg.valueMin ||
            value > lay.levels[level].cfg.valueMax) {
            throw std::invalid_argument(
                "published relocation value is outside the layout");
        }
        if (std::find(involved_levels.begin(), involved_levels.end(), level) ==
            involved_levels.end()) {
            involved_levels.push_back(level);
        }
    };
    include_value(output_value);
    for (uint16_t value : input_values) include_value(value);

    uint64_t replacement_overlap = 0;
    uint64_t widen_overlap = 0;
    auto observe_chunk = [&](const LevelState& level, uint64_t chunk_idx,
                             bool authoritative_parent,
                             const LevelState* successor) {
        LockLevelChunk(level, chunk_idx);
        const Chunk* chunk = LoadChunkAt(
            level.storage->chunk_segs, chunk_idx - level.baseChunk);
        if (chunk != nullptr) {
            const uint64_t charged = TrlChunkEntriesCapacity(*chunk);
            replacement_overlap = std::max(replacement_overlap, charged);
            if (authoritative_parent && successor != nullptr &&
                chunk->elementCount != 0) {
                const bool narrowing = successor->cfg.bitSpacePower <
                    level.cfg.bitSpacePower;
                const uint32_t promoted = narrowing ? 0u :
                    successor->cfg.bitSpacePower - level.cfg.bitSpacePower;
                if (promoted > kMaxLazyWidenBitsPerMigration) {
                    std::abort();
                }
                widen_overlap = std::max(
                    widen_overlap,
                    LazyWidenParentTransientUpperBound(
                        narrowing && chunk->elementCount > UINT32_MAX / 2u
                            ? UINT32_MAX : chunk->elementCount * (narrowing ? 2u : 1u),
                        successor->bitsPerEntry, uint64_t{1} << promoted));
            }
        }
        UnlockLevelChunk(level, chunk_idx);
    };

    for (uint32_t level_idx : involved_levels) {
        const LevelState& main = lay.levels[level_idx];
        const auto [main_begin, main_end] = domain_chunk_range(main);
        const bool modified =
            MigrationForLevel(lay, level_idx) != nullptr && MigrationForLevel(lay, level_idx)->lazy_regeneration_widen &&
            MigrationForLevel(lay, level_idx)->modified_level == level_idx;
        const LevelState* successor = modified
            ? &MigrationForLevel(lay, level_idx)->staging_levels[level_idx] : nullptr;
        for (uint64_t chunk_idx = main_begin;
             chunk_idx < main_end; ++chunk_idx) {
            const bool authoritative = modified &&
                MigrationAuthority(lay, MigrationForLevel(lay, level_idx), chunk_idx) != 0;
            observe_chunk(main, chunk_idx, authoritative, successor);
        }
        if (!modified) continue;

        const auto [staging_begin, staging_end] =
            domain_chunk_range(*successor);
        for (uint64_t chunk_idx = staging_begin;
             chunk_idx < staging_end; ++chunk_idx) {
            observe_chunk(*successor, chunk_idx, false, nullptr);
        }
    }
    return std::max(replacement_overlap, widen_overlap);
}

TRLMap::PublishedRelocationStats
TRLMap::RelocatePublishedHashBatchWidthFrozen(
    uint64_t* hashes, uint8_t* masks, size_t n, size_t mask_bytes,
    uint16_t output_value, const std::vector<uint16_t>& input_values,
    int32_t deferred_source_level, bool packed_sources_only,
    unsigned known_prefix_bits, bool has_discard_bit) {
    if (known_prefix_bits > 64)
        throw std::invalid_argument("invalid published route relocation prefix");
    if (n == 0) return {};
    if (hashes == nullptr ||
        (mask_bytes != 0 && masks == nullptr) ||
        mask_bytes != (input_values.size() + static_cast<size_t>(has_discard_bit) + 7u) / 8u) {
        throw std::invalid_argument("invalid published route provenance batch");
    }
    if (mask_bytes != 0 && n > SIZE_MAX / mask_bytes)
        throw std::length_error("published route provenance batch is too large");
    if (packed_sources_only &&
        delta_entries_.load(std::memory_order_acquire) != 0) {
        throw std::logic_error(
            "packed-only published relocation found insert-delta entries");
    }

    // A whole-level source is kept authoritative until every destination
    // frontier is readable. Mark its input positions once, then erase only
    // those provenance bits from the per-batch mutation stream. Destination
    // insertion and stable-output refresh still use the same exact record;
    // only the redundant per-key source repack is deferred to one level reset.
    std::vector<uint8_t> deferred_inputs(input_values.size(), 0);
    if (deferred_source_level >= 0) {
        RcuReadGuard rcu;
        const Layout& lay = *rcu_dereference(layout_);
        const uint32_t source_level =
            static_cast<uint32_t>(deferred_source_level);
        if (source_level >= lay.levels.size() || lay.levels.empty()) {
            throw std::invalid_argument(
                "published deferred source level is outside the layout");
        }
        const uint32_t output_level = LevelForValue(lay.levels, output_value);
        if (output_level >= lay.levels.size() || output_level == source_level ||
            output_value < lay.levels[output_level].cfg.valueMin ||
            output_value > lay.levels[output_level].cfg.valueMax) {
            throw std::invalid_argument(
                "published deferred source aliases the destination level");
        }
        bool saw_source = false;
        for (size_t vi = 0; vi < input_values.size(); ++vi) {
            const uint16_t value = input_values[vi];
            const uint32_t level = LevelForValue(lay.levels, value);
            if (level >= lay.levels.size() ||
                value < lay.levels[level].cfg.valueMin ||
                value > lay.levels[level].cfg.valueMax) {
                throw std::invalid_argument(
                    "published deferred input is outside the layout");
            }
            if (level == source_level) {
                deferred_inputs[vi] = 1;
                saw_source = true;
            } else if (level != output_level) {
                throw std::invalid_argument(
                    "published deferred transfer spans a third level");
            }
        }
        if (!saw_source) {
            throw std::invalid_argument(
                "published deferred source level has no input");
        }
    }

    const auto sort_begin = std::chrono::steady_clock::now();
    // Numeric hash order is chunk order at every TRL level, regardless of
    // that level's bsp, so one coupled in-place ordering serves destination
    // insertion and every source retirement level.
    SortPublishedRecordsInPlace(hashes, masks, n, mask_bytes, known_prefix_bits);

    // A bottom generation changes physical files while retaining one stable
    // logical route value. For every output hash already contributed by that
    // value, keep exactly one such source witness: clear its provenance bit so
    // retirement consumes only redundant same-value copies and upper inputs.
    // Newcomers still need a destination insert. The two subsets are disjoint,
    // so their combined hash-vector storage never exceeds the original batch.
    const bool refresh_stable = ValueWidthRefreshActive(output_value);
    const bool has_stable_input = std::find(
        input_values.begin(), input_values.end(), output_value) !=
        input_values.end();
    size_t insert_count = 0;
    size_t reuse_count = 0;
    size_t discard_count = 0;
    uint64_t source_routes = 0;
    uint64_t deferred_routes = 0;
    std::vector<uint8_t> retained_actions;
    const bool has_actions = has_stable_input || has_discard_bit;
    if (has_actions) retained_actions.resize(n, 0);
    if (!has_actions && deferred_source_level < 0) {
        // Every output needs a new destination witness. There is no stable
        // source action to classify or deferred bit to erase: count the compact
        // masks directly instead of testing every input position for every key.
        source_routes = detail::CountPublishedSourceRoutes(
            masks, n, input_values.size());
        insert_count = n;
    } else {
        for (size_t hi = 0; hi < n; ++hi) {
            bool discard = false;
            if (has_discard_bit) {
                const size_t flag_byte = hi * mask_bytes + input_values.size() / 8u;
                const uint8_t flag = uint8_t{1} << (input_values.size() % 8u);
                discard = (masks[flag_byte] & flag) != 0;
                masks[flag_byte] &= static_cast<uint8_t>(~flag);
            }
            size_t retained = input_values.size();
            for (size_t vi = 0; vi < input_values.size(); ++vi) {
                const uint8_t bit = static_cast<uint8_t>(1u << (vi % 8u));
                if ((masks[hi * mask_bytes + vi / 8u] & bit) == 0) continue;
                if (source_routes == UINT64_MAX) std::abort();
                ++source_routes;
                if (deferred_inputs[vi] != 0) {
                    if (deferred_routes == UINT64_MAX) std::abort();
                    ++deferred_routes;
                    masks[hi * mask_bytes + vi / 8u] &=
                        static_cast<uint8_t>(~bit);
                }
                if (retained == input_values.size() &&
                    input_values[vi] == output_value) {
                    retained = vi;
                }
            }
            if (discard) {
                ++discard_count;
                // State 3 has no remaining destination action. Keep every
                // source bit, including the stable bottom's own witness.
                retained_actions[hi] = 3;
            } else if (retained == input_values.size()) {
                ++insert_count;
            } else {
                ++reuse_count;
                retained_actions[hi] = 1;
                masks[hi * mask_bytes + retained / 8u] &=
                    static_cast<uint8_t>(~(1u << (retained % 8u)));
            }
        }
    }

    const auto classified = std::chrono::steady_clock::now();

    // During a stable-value regeneration epoch, new writes append full-width
    // witnesses behind old resident prefixes. When this frontier contains a
    // retained stable witness, install those newcomers and regenerate/retire
    // the destination physical level in one chunk replacement. This preserves
    // output-before-source visibility while eliminating the former second
    // scan/rebuild of every touched bottom chunk.
    const bool append_full_width = refresh_stable;
    bool fuse_destination = refresh_stable && reuse_count != 0;
    if (!refresh_stable && !has_actions && packed_sources_only && insert_count != 0) {
        RcuReadGuard rcu;
        const Layout& layout = *rcu_dereference(layout_);
        const uint32_t destination = LevelForValue(layout.levels, output_value);
        // An atomic chunk replacement can publish the new destination and
        // retire same-level inputs together. Cross-level inputs remain until
        // every destination chunk in this batch is visible below.
        // A widening destination already has a fused parent-split/insertion
        // kernel. Preserve that path; fusing retirement here would first split
        // the parent separately and then rewrite the resulting child again.
        if (MigrationForLevel(layout, destination) == nullptr) {
            for (uint16_t input : input_values)
                fuse_destination = fuse_destination ||
                    LevelForValue(layout.levels, input) == destination;
        }
    }
    if (insert_count != 0) {
        if (output_value < kTrlMaxValueId)
            value_entries_[output_value].fetch_add(
                insert_count, std::memory_order_relaxed);
    }

    uint64_t fused_removed_routes = 0;
    uint64_t fused_ns = 0;
    PublishedRelocationStats stats;
    if (fuse_destination) {
        ObservePublishedInsertionDuplication(
            hashes, has_actions ? retained_actions.data() : nullptr, n, insert_count, output_value);
        const auto fused_begin = std::chrono::steady_clock::now();
        fused_removed_routes = FusePublishedDestinationWidthFrozen(
            hashes, masks, n, mask_bytes, input_values, output_value,
            has_actions ? retained_actions.data() : nullptr, insert_count, &stats.fused_locks);
        fused_ns = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now() - fused_begin).count());
    } else if (insert_count != 0) {
        PutPublishedHashBatchWidthFrozen(
            hashes, has_actions ? retained_actions.data() : nullptr,
            n, insert_count, output_value, append_full_width,
            &stats.insert_locks);
    }
    const auto inserted = std::chrono::steady_clock::now();

    // Keep the one-byte action stream only when the fused mutation must turn
    // retained old-width witnesses into full-width suffix entries. Ordinary
    // stable reuse has no destination-side mutation after classification.
    uint8_t* refresh_actions = nullptr;
    if (refresh_stable && reuse_count != 0) {
        refresh_actions = retained_actions.data();
    } else {
        std::vector<uint8_t>{}.swap(retained_actions);
    }

    AdjustTransientDuplicateEntries(
        static_cast<int64_t>(insert_count));
    struct TransientGuard {
        TRLMap* map;
        uint64_t count;
        bool release;
        ~TransientGuard() {
            if (release) {
                map->AdjustTransientDuplicateEntries(
                    -static_cast<int64_t>(count));
            }
        }
    } transient_guard{
        this, static_cast<uint64_t>(insert_count),
        deferred_source_level < 0};
    if (deferred_source_level >= 0 && insert_count > deferred_routes) {
        LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
            axiom::DiagnosticPrintf(log,
                         "[trlmap] FATAL destination insertion lacks deferred "
                         "source coverage inserted=%zu deferred=%llu\n",
                         insert_count,
                         static_cast<unsigned long long>(deferred_routes));
        });
        std::abort();
    }
    const uint64_t remaining_removed_routes =
        MutatePublishedRoutesBySortedProvenanceWidthFrozen(
            hashes, masks, n, mask_bytes, input_values, output_value,
            refresh_actions, refresh_stable && reuse_count != 0,
            fuse_destination, &stats.remove_locks);
    if (remaining_removed_routes > UINT64_MAX - fused_removed_routes)
        std::abort();
    const uint64_t removed_routes =
        fused_removed_routes + remaining_removed_routes;
    const auto removed = std::chrono::steady_clock::now();
    if (reuse_count > source_routes ||
        deferred_routes > source_routes - reuse_count ||
        removed_routes != source_routes - reuse_count - deferred_routes) {
        std::abort();
    }
    stats.discarded_records = discard_count;
    stats.source_routes = source_routes;
    stats.inserted_routes = static_cast<uint64_t>(insert_count);
    stats.reused_routes = static_cast<uint64_t>(reuse_count);
    stats.refreshed_routes =
        refresh_stable ? static_cast<uint64_t>(reuse_count) : 0;
    stats.fused_routes = fuse_destination
        ? static_cast<uint64_t>(n) : 0;
    stats.removed_routes = removed_routes;
    stats.deferred_routes = deferred_routes;
    stats.sort_ns = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            classified - sort_begin).count());
    stats.insert_ns = fuse_destination ? 0 : static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            inserted - classified).count());
    stats.fused_ns = fused_ns;
    stats.remove_ns = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            removed - inserted).count());
    return stats;
}

struct TRLMap::PublishedSourceRetirementEpoch::Impl {
    TRLMap* map = nullptr;
    uint32_t source_level = 0;
    LevelState source;
    std::atomic<uint64_t> active_domains{0};
    std::atomic<uint64_t> retired_routes{0};
    std::atomic<bool> finished{false};
    bool writer_gate_closed = false;
    std::vector<Chunk*> victims;

    Impl(TRLMap* owner, uint32_t level, const LevelState& state)
        : map(owner), source_level(level), source(state) {
        victims.reserve(source.storage->num_segs);
    }
};

TRLMap::PublishedSourceRetirementEpoch::PublishedSourceRetirementEpoch(
    std::unique_ptr<Impl> impl)
    : impl_(std::move(impl)) {}

TRLMap::PublishedSourceRetirementEpoch::~PublishedSourceRetirementEpoch() {
    if (impl_ != nullptr &&
        !impl_->finished.load(std::memory_order_acquire)) {
        impl_->map->FinishPublishedRouteSourceRetirement(*this);
    }
}

TRLMap::PublishedSourceRetirementEpoch::PublishedSourceRetirementEpoch(
    PublishedSourceRetirementEpoch&& other) noexcept
    : impl_(std::move(other.impl_)) {}

TRLMap::PublishedSourceRetirementEpoch&
TRLMap::PublishedSourceRetirementEpoch::operator=(
    PublishedSourceRetirementEpoch&& other) noexcept {
    if (this == &other) return *this;
    if (impl_ != nullptr &&
        !impl_->finished.load(std::memory_order_acquire)) {
        impl_->map->FinishPublishedRouteSourceRetirement(*this);
    }
    impl_ = std::move(other.impl_);
    return *this;
}

std::unique_ptr<TRLMap::PublishedSourceRetirementEpoch>
TRLMap::BeginPublishedRouteSourceRetirement(uint32_t source_level) {
    if (source_level >= kTrlMaxLevels) {
        throw std::invalid_argument(
            "invalid published source-retirement epoch level");
    }
    if (delta_entries_.load(std::memory_order_acquire) != 0) {
        throw std::logic_error(
            "published source-retirement epoch has undrained insert delta");
    }

    // Synchronize with a geometry writer which may already be in flight, then
    // publish a level-local pin before releasing the shared side. Geometry
    // writers recheck the pin after acquiring the exclusive side.
    std::shared_lock<std::shared_mutex> freeze(width_freeze_);
    std::lock_guard<std::mutex> layout_lock(widen_mutex_);
    Layout* cur = layout_;
    if (cur == nullptr || source_level >= cur->levels.size() ||
        source_level >= level_packed_entry_counts_len_) {
        throw std::invalid_argument(
            "published source-retirement epoch level is outside the layout");
    }
    if (MigrationForLevel(*cur, source_level) != nullptr && MigrationForLevel(*cur, source_level)->modified_level == source_level) {
        throw std::logic_error(
            "published source-retirement epoch level is migrating");
    }

    auto token = std::unique_ptr<PublishedSourceRetirementEpoch>(
        new PublishedSourceRetirementEpoch(
            std::make_unique<PublishedSourceRetirementEpoch::Impl>(
                this, source_level, cur->levels[source_level])));
    for (;;) {
        uint32_t expected_writers = 0;
        if (level_writers_[source_level].compare_exchange_strong(
                expected_writers, kLevelWritersClosed,
                std::memory_order_acq_rel, std::memory_order_acquire)) {
            break;
        }
        if ((expected_writers & kLevelWritersClosed) != 0) {
            token->impl_->finished.store(true, std::memory_order_release);
            throw std::logic_error(
                "published source-retirement epoch found a closed writer gate");
        }
        // A writer admitted before the compaction claim may still be posting
        // its packed count. No new source writer is legal after that claim, so
        // let the bounded incumbent drain and then close the exact-zero gate.
        std::this_thread::yield();
    }
    token->impl_->writer_gate_closed = true;
    const uint32_t prior =
        published_source_retirement_refs_[source_level].fetch_add(
            1, std::memory_order_acq_rel);
    if (prior != 0) std::abort();
    return token;
}

uint64_t TRLMap::RetirePublishedRouteSourceDomain(
    PublishedSourceRetirementEpoch& epoch, unsigned domain_bits,
    uint64_t domain, uint64_t expected_routes,
    uint64_t transient_duplicate_routes) {
    auto* impl = epoch.impl_.get();
    if (impl == nullptr || impl->map != this ||
        !impl->writer_gate_closed ||
        impl->finished.load(std::memory_order_acquire) || domain_bits >= 64 ||
        transient_duplicate_routes > expected_routes ||
        transient_duplicate_routes > static_cast<uint64_t>(INT64_MAX)) {
        throw std::invalid_argument("invalid published source-domain retirement");
    }
    if (delta_entries_.load(std::memory_order_acquire) != 0) {
        throw std::logic_error(
            "published source-domain retirement has undrained insert delta");
    }

    const uint64_t active_before =
        impl->active_domains.fetch_add(1, std::memory_order_acq_rel);
    if (active_before == UINT64_MAX) std::abort();
    struct ActiveDomainGuard {
        std::atomic<uint64_t>& active;
        ~ActiveDomainGuard() {
            const uint64_t prior = active.fetch_sub(1, std::memory_order_acq_rel);
            if (prior == 0) std::abort();
        }
    } active_guard{impl->active_domains};

    // The captured LevelState owns the physical store, and the epoch's
    // level-local pin makes every source geometry writer defer. Avoid the
    // map-wide width freeze here: an unrelated queued geometry writer must not
    // convoy later retirement waves.
    {
        RcuReadGuard rcu;
        const Layout* cur = rcu_dereference(layout_);
        if (cur == nullptr || impl->source_level >= cur->levels.size() ||
            (MigrationForLevel(*cur, impl->source_level) != nullptr &&
             MigrationForLevel(*cur, impl->source_level)->modified_level == impl->source_level)) {
            throw std::logic_error(
                "published source-domain epoch lost stable source geometry");
        }
        const LevelState& current = cur->levels[impl->source_level];
        if (current.storage.get() != impl->source.storage.get() ||
            current.chunkCount != impl->source.chunkCount ||
            current.bitsPerEntry != impl->source.bitsPerEntry ||
            current.cfg.bitSpacePower != impl->source.cfg.bitSpacePower ||
            current.cfg.valueMin != impl->source.cfg.valueMin ||
            current.cfg.valueMax != impl->source.cfg.valueMax) {
            std::fprintf(
                stderr,
                "[trlmap] source-retirement geometry drift level=%u "
                "storage=%p/%p chunks=%llu/%llu bpe=%u/%u bsp=%u/%u "
                "values=%u..%u/%u..%u\n",
                impl->source_level,
                static_cast<void*>(current.storage.get()),
                static_cast<void*>(impl->source.storage.get()),
                static_cast<unsigned long long>(current.chunkCount),
                static_cast<unsigned long long>(impl->source.chunkCount),
                current.bitsPerEntry, impl->source.bitsPerEntry,
                static_cast<unsigned>(current.cfg.bitSpacePower),
                static_cast<unsigned>(impl->source.cfg.bitSpacePower),
                static_cast<unsigned>(current.cfg.valueMin),
                static_cast<unsigned>(current.cfg.valueMax),
                static_cast<unsigned>(impl->source.cfg.valueMin),
                static_cast<unsigned>(impl->source.cfg.valueMax));
            throw std::logic_error(
                "published source-domain epoch source geometry changed");
        }
    }

    const LevelState& st = impl->source;
    const unsigned chunk_prefix_bits =
        st.cfg.bitSpacePower > kTrlSlotsPerChunkLog2
            ? st.cfg.bitSpacePower - kTrlSlotsPerChunkLog2
            : 0U;
    if (domain_bits > chunk_prefix_bits) {
        throw std::invalid_argument(
            "published source domain splits a source chunk");
    }
    const uint64_t domain_count = uint64_t{1} << domain_bits;
    if (domain >= domain_count || st.chunkCount % domain_count != 0) {
        throw std::invalid_argument(
            "published source domain is outside the source geometry");
    }
    const uint64_t chunks_per_domain = st.chunkCount / domain_count;
    const uint64_t local_begin = domain * chunks_per_domain;
    const uint64_t local_end = local_begin + chunks_per_domain;

    // First prove the complete disjoint range, then clear it. A provenance
    // mismatch therefore leaves this domain intact.
    uint64_t removed = 0;
    for (uint64_t local = local_begin; local < local_end; ++local) {
        const uint64_t cidx = st.baseChunk + local;
        LockLevelChunk(st, cidx);
        const Chunk* chunk = LoadLevelChunk(st, cidx);
        if (chunk != nullptr) {
            if (removed > UINT64_MAX - chunk->elementCount) std::abort();
            removed += chunk->elementCount;
        }
        UnlockLevelChunk(st, cidx);
    }
    if (removed != expected_routes) {
        LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
            axiom::DiagnosticPrintf(log,
                         "[trlmap] FATAL source-domain population mismatch "
                         "level=%u bits=%u domain=%llu resident=%llu "
                         "expected=%llu\n",
                         impl->source_level, domain_bits,
                         static_cast<unsigned long long>(domain),
                         static_cast<unsigned long long>(removed),
                         static_cast<unsigned long long>(expected_routes));
        });
        // The complete domain was checked with every chunk lock released.
        // Keep all source payloads and counts intact when provenance does not
        // authorize retirement; the caller must drain its accepted siblings.
        DiagnosticScope diagnostics(diagnostics_.context());
        FailInvariant("trl-source-domain-population", io_retry_owner_);
    }

    for (uint64_t local = local_begin; local < local_end; ++local) {
        const uint64_t cidx = st.baseChunk + local;
        LockLevelChunk(st, cidx);
        Chunk* chunk = LoadLevelChunk(st, cidx);
        if (chunk != nullptr) {
            if (chunk->entries_handle != 0) {
                TrlEntriesFree(chunk->entries_handle);
                TrlStoreEntriesHandle(*chunk, 0);
            }
            TrlStoreElementCount(*chunk, 0);
            TrlChunkSetEntriesCapacity(*chunk, 0);
            chunk->bitmap.fill(0);
            if (!ValidateChunkLocked(*chunk, st.bitsPerEntry,
                                     "retire-source-domain-post", cidx, diagnostics_.context())) {
                std::abort();
            }
        }
        UnlockLevelChunk(st, cidx);
    }

    uint64_t resident_after =
        level_packed_entry_counts_[impl->source_level].load(
            std::memory_order_acquire);
    if (removed != 0) {
        const uint64_t prior =
            level_packed_entry_counts_[impl->source_level].fetch_sub(
                removed, std::memory_order_acq_rel);
        if (prior < removed) std::abort();
        resident_after = prior - removed;
    }
    if (resident_after == 0) {
        for (uint32_t value = st.cfg.valueMin;
             value <= st.cfg.valueMax; ++value) {
            if (value < kTrlMaxValueId) {
                value_entries_[value].store(0, std::memory_order_relaxed);
            }
            if (value == UINT16_MAX) break;
        }
    }
    if (transient_duplicate_routes != 0) {
        AdjustTransientDuplicateEntries(
            -static_cast<int64_t>(transient_duplicate_routes));
    }
    impl->retired_routes.fetch_add(removed, std::memory_order_relaxed);
    return removed;
}

void TRLMap::FinishPublishedRouteSourceRetirement(
    PublishedSourceRetirementEpoch& epoch) noexcept {
    auto* impl = epoch.impl_.get();
    if (impl == nullptr || impl->map != this) std::abort();
    if (impl->finished.load(std::memory_order_acquire)) return;
    if (!impl->writer_gate_closed ||
        impl->active_domains.load(std::memory_order_acquire) != 0) {
        std::abort();
    }

    // No source writer can attach or populate a segment, and every domain
    // worker has joined. Empty scans are therefore race-free without the
    // global layout mutex. Delaying only the small chunk skeletons until this
    // join lets payload buffers retire progressively while collapsing hundreds
    // of per-domain RCU waits into one.
    std::vector<Chunk*>& victims = impl->victims;
    victims.clear();
    if (LazySegmentsEnabled()) {
        g_release_calls.fetch_add(1, std::memory_order_relaxed);
        std::lock_guard<std::mutex> attach_lock(seg_attach_mutex_);
        const LevelState& st = impl->source;
        for (size_t seg_idx = 0; seg_idx < st.storage->num_segs; ++seg_idx) {
            Chunk* seg = LoadChunkSegment(st.storage->chunk_segs, seg_idx);
            if (seg == nullptr) continue;
            bool empty = true;
            for (size_t i = 0; i < kChunksPerSeg; ++i) {
                if (seg[i].elementCount != 0 || seg[i].entries_handle != 0) {
                    empty = false;
                    break;
                }
            }
            if (!empty) continue;
            Chunk* detached = __atomic_exchange_n(
                &st.storage->chunk_segs[seg_idx],
                static_cast<Chunk*>(nullptr), __ATOMIC_ACQ_REL);
            if (detached != seg) std::abort();
            victims.push_back(detached);
        }
    }
    if (!victims.empty()) {
        g_seg_frees.fetch_add(victims.size(), std::memory_order_relaxed);
        TrlSynchronizeRcu();
        for (Chunk* seg : victims) FreeChunkSegment(seg);
    }

    const uint32_t gate =
        level_writers_[impl->source_level].exchange(
            0, std::memory_order_release);
    if (gate != kLevelWritersClosed) std::abort();
    const uint32_t refs =
        published_source_retirement_refs_[impl->source_level].fetch_sub(
            1, std::memory_order_acq_rel);
    if (refs != 1) std::abort();
    impl->writer_gate_closed = false;
    impl->finished.store(true, std::memory_order_release);
}

uint64_t TRLMap::RetirePublishedRouteSourceDomain(
    uint32_t source_level, unsigned domain_bits, uint64_t domain,
    uint64_t expected_routes, uint64_t transient_duplicate_routes) {
    auto epoch = BeginPublishedRouteSourceRetirement(source_level);
    const uint64_t removed = RetirePublishedRouteSourceDomain(
        *epoch, domain_bits, domain, expected_routes,
        transient_duplicate_routes);
    FinishPublishedRouteSourceRetirement(*epoch);
    return removed;
}

uint64_t TRLMap::RetirePublishedRouteSourceLevel(
    uint32_t source_level, uint64_t expected_routes,
    uint64_t transient_duplicate_routes) {
    if (source_level >= kTrlMaxLevels ||
        transient_duplicate_routes > expected_routes ||
        transient_duplicate_routes > static_cast<uint64_t>(INT64_MAX)) {
        throw std::invalid_argument("invalid published bulk source retirement");
    }
    // Relocation is defined over packed storage. A nonempty insert delta would
    // be an uncounted second authority that ResetLevelSlot cannot retire.
    if (delta_entries_.load(std::memory_order_acquire) != 0) {
        throw std::logic_error(
            "published bulk source retirement has undrained insert delta");
    }

    // Join with every shared relocation freeze and exclude geometry changes
    // across the population proof and reset. Lock order matches the ordinary
    // geometry writers: width freeze before widen_mutex_ inside ResetLevelSlot.
    std::unique_lock<std::shared_mutex> freeze(width_freeze_);
    const size_t level_count =
        level_packed_entry_counts_len_.load(std::memory_order_acquire);
    if (source_level >= level_count) {
        throw std::invalid_argument(
            "published bulk source level is outside the layout");
    }
    const uint64_t resident = GetLevelPackedEntryCount(source_level);
    if (resident != expected_routes) {
        LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
            axiom::DiagnosticPrintf(log,
                         "[trlmap] FATAL bulk source population mismatch "
                         "level=%u resident=%llu expected=%llu\n",
                         source_level,
                         static_cast<unsigned long long>(resident),
                         static_cast<unsigned long long>(expected_routes));
        });
        std::abort();
    }

    ResetLevelSlot(source_level);
    const uint64_t remaining = GetLevelPackedEntryCount(source_level);
    if (remaining != 0) {
        LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
            axiom::DiagnosticPrintf(log,
                         "[trlmap] FATAL bulk source retirement incomplete "
                         "level=%u remaining=%llu\n",
                         source_level,
                         static_cast<unsigned long long>(remaining));
        });
        std::abort();
    }
    if (transient_duplicate_routes != 0) {
        AdjustTransientDuplicateEntries(
            -static_cast<int64_t>(transient_duplicate_routes));
    }
    return resident;
}

unsigned TRLMap::MinChunkPrefixBitsWidthFrozen(
    const std::vector<uint16_t>& values, bool include_lazy_parents) const {
    RcuReadGuard rcu;
    const Layout& lay = *rcu_dereference(layout_);
    unsigned result = 64;
    for (uint16_t value : values) {
        const uint32_t li = LevelForValue(lay.levels, value);
        const LevelState& st =
            (!include_lazy_parents || (MigrationForLevel(lay, li) != nullptr && MigrationForLevel(lay, li)->lazy_narrow)) &&
                    MigrationForLevel(lay, li) != nullptr && MigrationForLevel(lay, li)->lazy_regeneration_widen &&
                    MigrationForLevel(lay, li)->modified_level == li
                ? MigrationForLevel(lay, li)->staging_levels[li] : lay.levels[li];
        const unsigned bsp = st.cfg.bitSpacePower;
        result = std::min(result,
                          bsp > kTrlSlotsPerChunkLog2
                              ? bsp - kTrlSlotsPerChunkLog2
                              : 0U);
    }
    return result == 64 ? 0 : result;
}

uint64_t TRLMap::CountPackedEntriesForValuesWidthFrozen(
    const std::vector<uint16_t>& values) const {
    if (values.empty()) return 0;
    RcuReadGuard rcu;
    const Layout& lay = *rcu_dereference(layout_);
    uint64_t count = 0;
    auto count_chunk_locked = [&](const LevelState& st, uint64_t cidx) {
        const Chunk* chunk = LoadLevelChunk(st, cidx);
        if (chunk != nullptr) {
            const uint8_t* entries = chunk->entries_handle
                ? PinEntries(chunk->entries_handle) : nullptr;
            for (uint32_t ei = 0;
                 entries != nullptr && ei < chunk->elementCount; ++ei) {
                const size_t bit = static_cast<size_t>(ei) * st.bitsPerEntry;
                const uint64_t local = UnpackBits(
                    entries, bit + 1 + st.cfg.lookaheadBits,
                    st.cfg.valueBits);
                const uint16_t value = static_cast<uint16_t>(
                    st.cfg.valueMin + local);
                count += std::find(values.begin(), values.end(), value) !=
                         values.end();
            }
            if (entries != nullptr) ReleaseEntries(chunk->entries_handle);
        }
    };
    auto count_chunk = [&](const LevelState& st, uint64_t cidx) {
        LockLevelChunk(st, cidx);
        count_chunk_locked(st, cidx);
        UnlockLevelChunk(st, cidx);
    };
    for (size_t li = 0; li < lay.levels.size(); ++li) {
        const LevelState& old = lay.levels[li];
        bool relevant = false;
        for (uint16_t value : values)
            relevant = relevant || LevelForValue(lay.levels, value) == li;
        if (!relevant) continue;
        if (MigrationForLevel(lay, li) == nullptr || !MigrationForLevel(lay, li)->lazy_regeneration_widen ||
            MigrationForLevel(lay, li)->modified_level != li) {
            for (uint64_t lc = 0; lc < old.chunkCount; ++lc)
                count_chunk(old, old.baseChunk + lc);
            continue;
        }
        const LevelState& staged = MigrationForLevel(lay, li)->staging_levels[li];
        if (MigrationForLevel(lay, li)->lazy_narrow) {
            for (uint64_t lc = 0; lc < old.chunkCount; lc += 2) {
                const uint64_t first = old.baseChunk + lc;
                LockLevelChunk(old, first);
                LockLevelChunk(old, first + 1);
                const bool authoritative = MigrationAuthority(lay, MigrationForLevel(lay, li), first) != 0;
                if (authoritative) {
                    count_chunk_locked(old, first);
                    count_chunk_locked(old, first + 1);
                }
                UnlockLevelChunk(old, first + 1);
                UnlockLevelChunk(old, first);
                if (!authoritative) count_chunk(staged, staged.baseChunk + lc / 2);
            }
            continue;
        }
        const uint32_t delta =
            staged.cfg.bitSpacePower - old.cfg.bitSpacePower;
        if (delta >= 63) std::abort();
        const uint64_t fanout = uint64_t{1} << delta;
        for (uint64_t lc = 0; lc < old.chunkCount; ++lc) {
            const uint64_t old_chunk = old.baseChunk + lc;
            if (MigrationAuthority(lay, MigrationForLevel(lay, li), old_chunk) != 0) {
                count_chunk(old, old_chunk);
            } else {
                const uint64_t first = staged.baseChunk + fanout * lc;
                for (uint64_t child = 0; child < fanout; ++child)
                    count_chunk(staged, first + child);
            }
        }
    }
    return count;
}

void TRLMap::DeltaInsert(const uint64_t* hashes, size_t n, uint16_t value) {
    for (size_t i = 0; i < n; ++i) {
        DeltaShard& sh = delta_[DeltaShardFor(hashes[i])];
        std::lock_guard<std::mutex> lk(sh.mu);
        auto& vals = sh.map[hashes[i]];
        if (std::find(vals.begin(), vals.end(), value) == vals.end()) {
            vals.push_back(value);
            delta_entries_.fetch_add(1, std::memory_order_relaxed);
        }
    }
}

void TRLMap::DeltaFold() {
    // Drain every shard, group by value, and pay the dense rebuild once per
    // distinct value instead of once per batch.
    std::unordered_map<uint16_t, std::vector<uint64_t>> by_value;
    uint64_t drained = 0;
    for (size_t s = 0; s < kDeltaShards; ++s) {
        DeltaShard& sh = delta_[s];
        std::lock_guard<std::mutex> lk(sh.mu);
        for (auto& kv : sh.map)
            for (uint16_t v : kv.second) {
                by_value[v].push_back(kv.first);
                ++drained;
            }
        sh.map.clear();
    }
    // Inserts may land in a shard already visited above, and another folder
    // may drain later shards concurrently.  Only subtract entries this pass
    // actually removed; store(0) erased the accounting for those concurrent
    // survivors and could leave the bounded delta permanently above its
    // intended population without triggering another fold.
    if (drained != 0)
        delta_entries_.fetch_sub(drained, std::memory_order_relaxed);
    for (auto& e : by_value)
        if (!e.second.empty())
            PutHashBatchDirect(e.second.data(), e.second.size(), e.first,
                               std::string(), false, false, false, false,
                               false);
}

void TRLMap::DrainInsertDelta() {
    if (delta_cap_ != 0) DeltaFold();
}

// ── SAMPLED DUPLICATION OBSERVER ────────────────────────────────────────────
// See ArmDupWatch in the header for what this measures and why it cannot be
// read off tier_dedup_ratio_ instead.

// 0 disables the observer. Read once: the value cannot change within a run, and
// a static local's initialisation is thread-safe.
static uint64_t DupSampleStride() {
    static const uint64_t s = [] {
        const char* e = std::getenv("AXIOM_DUP_SAMPLE");
        if (e == nullptr) return uint64_t{128};
        const long long v = std::atoll(e);
        return v > 0 ? static_cast<uint64_t>(v) : uint64_t{0};
    }();
    return s;
}

void TRLMap::ArmDupWatch(uint32_t src_level, uint32_t dst_level) {
    if (src_level >= kTrlMaxLevels || src_level == dst_level) return;
    DupWatch& w = dup_watch_[src_level];
    // A CHANGED destination invalidates every sample already taken: they
    // describe membership in a level that is no longer the one this source will
    // be merged into. Re-arming the SAME pair is a no-op so counts accumulate
    // across the whole generation the source spends filling.
    if (w.dst.load(std::memory_order_relaxed) == dst_level) return;
    w.samples.store(0, std::memory_order_relaxed);
    w.hits.store(0, std::memory_order_relaxed);
    w.decoy_hits.store(0, std::memory_order_relaxed);
    w.dst.store(dst_level, std::memory_order_relaxed);
}

void TRLMap::RetargetDupWatch(uint32_t src_level, uint32_t dst_level) {
    if (src_level >= kTrlMaxLevels || src_level == dst_level) return;
    DupWatch& w = dup_watch_[src_level];
    // Only ever moves an ALREADY ARMED watch: retargeting an unarmed one would
    // start sampling against a destination nobody asked for.
    if (w.dst.load(std::memory_order_relaxed) == kAllLevels) return;
    w.dst.store(dst_level, std::memory_order_relaxed);
}

void TRLMap::ClearDupWatch(uint32_t src_level) {
    if (src_level >= kTrlMaxLevels) return;
    DupWatch& w = dup_watch_[src_level];
    w.dst.store(kAllLevels, std::memory_order_relaxed);
    w.samples.store(0, std::memory_order_relaxed);
    w.hits.store(0, std::memory_order_relaxed);
    w.decoy_hits.store(0, std::memory_order_relaxed);
}

TRLMap::DupEstimate TRLMap::GetDupEstimate(uint32_t src_level) const {
    DupEstimate e;
    if (src_level >= kTrlMaxLevels) return e;
    const DupWatch& w = dup_watch_[src_level];
    e.dst = w.dst.load(std::memory_order_relaxed);
    e.samples = w.samples.load(std::memory_order_relaxed);
    e.hits = w.hits.load(std::memory_order_relaxed);
    e.decoy_hits = w.decoy_hits.load(std::memory_order_relaxed);
    if (e.dst == kAllLevels || e.samples == 0) return e;
    const double s = static_cast<double>(e.samples);
    e.fpr_measured = static_cast<double>(e.decoy_hits) / s;
    double d = (static_cast<double>(e.hits) - static_cast<double>(e.decoy_hits)) / s;
    if (d < 0.0) d = 0.0;
    if (d > 1.0) d = 1.0;
    e.dup_rate = d;
    // The analytic term this replaces, reported for comparison only: n/2^(bsp+la)
    // at the destination's CONFIGURED width, which entries drift below.
    {
        RcuReadGuard rcu;
        const Layout& lay = *rcu_dereference(layout_);
        if (e.dst < lay.levels.size()) {
            const auto& cfg = lay.levels[e.dst].cfg;
            const uint32_t k = static_cast<uint32_t>(cfg.bitSpacePower) + cfg.lookaheadBits;
            const uint64_t nd = e.dst < level_packed_entry_counts_len_
                                    ? level_packed_entry_counts_[e.dst].load(
                                          std::memory_order_relaxed)
                                    : 0;
            if (k < 64) e.fpr_analytic = static_cast<double>(nd) / std::pow(2.0, (double)k);
        }
    }
    // 4096 sampled probes puts the standard error of a ~0.5 rate near 0.8%,
    // which is an order of magnitude below the margin the sizing applies.
    e.valid = e.samples >= 4096;
    return e;
}

void TRLMap::ObserveDuplication(const uint64_t* hashes, size_t n, uint16_t value) {
    const uint64_t stride = DupSampleStride();
    if (stride == 0 || n == 0) return;
    uint32_t src;
    {
        RcuReadGuard rcu;
        const Layout& lay = *rcu_dereference(layout_);
        src = LevelForValue(lay.levels, value);
    }
    if (src >= kTrlMaxLevels) return;
    DupWatch& w = dup_watch_[src];
    const uint32_t dst = w.dst.load(std::memory_order_relaxed);
    if (dst == kAllLevels || dst == src) return;
    // Carry the sampling phase across calls so batches SHORTER than the stride
    // still contribute, and so index 0 (whatever the producer emits first) is
    // not the only slot ever sampled.
    const uint64_t t = w.tick.fetch_add(n, std::memory_order_relaxed);
    uint64_t samples = 0, hits = 0, dhits = 0;
    for (uint64_t i = (stride - (t % stride)) % stride; i < n; i += stride) {
        const uint64_t h = hashes[i];
        ++samples;
        if (!GetByHashInLevel(h, dst).empty()) ++hits;
        // DECOY. Golden-ratio XOR: a different slot, a different lookahead, and
        // a non-member with probability 1 - n/2^64. Probed against the same
        // level at the same instant, so its match rate is the false-match rate
        // at the widths those entries ACTUALLY carry right now.
        if (!GetByHashInLevel(h ^ 0x9E3779B97F4A7C15ULL, dst).empty()) ++dhits;
    }
    if (samples == 0) return;
    w.samples.fetch_add(samples, std::memory_order_relaxed);
    w.hits.fetch_add(hits, std::memory_order_relaxed);
    w.decoy_hits.fetch_add(dhits, std::memory_order_relaxed);
}

void TRLMap::ObservePublishedInsertionDuplication(
    const uint64_t* hashes, const uint8_t* retained_actions, size_t n,
    size_t insert_count, uint16_t value) {
    if (retained_actions == nullptr) {
        ObserveDuplication(hashes, insert_count, value);
        return;
    }
    const uint64_t stride = DupSampleStride();
    if (stride == 0 || insert_count == 0) return;
    uint32_t src;
    {
        RcuReadGuard rcu;
        const Layout& lay = *rcu_dereference(layout_);
        src = LevelForValue(lay.levels, value);
    }
    if (src >= kTrlMaxLevels) return;
    DupWatch& w = dup_watch_[src];
    const uint32_t dst = w.dst.load(std::memory_order_relaxed);
    if (dst == kAllLevels || dst == src) return;

    // Preserve ObserveDuplication's sampling cadence over the logical stream
    // of INSERTED hashes without compacting that stream into a second vector.
    // Reused stable witnesses do not represent destination inserts and must
    // not advance the observer's phase.
    const uint64_t t = w.tick.fetch_add(insert_count, std::memory_order_relaxed);
    uint64_t next_sample = (stride - (t % stride)) % stride;
    uint64_t inserted_ordinal = 0;
    uint64_t samples = 0, hits = 0, dhits = 0;
    for (size_t i = 0; i < n; ++i) {
        if (retained_actions[i] != 0) continue;
        if (inserted_ordinal == next_sample) {
            const uint64_t h = hashes[i];
            ++samples;
            if (!GetByHashInLevel(h, dst).empty()) ++hits;
            if (!GetByHashInLevel(h ^ UINT64_C(0x9E3779B97F4A7C15), dst).empty())
                ++dhits;
            if (next_sample > UINT64_MAX - stride) break;
            next_sample += stride;
        }
        ++inserted_ordinal;
    }
    if (samples == 0) return;
    w.samples.fetch_add(samples, std::memory_order_relaxed);
    w.hits.fetch_add(hits, std::memory_order_relaxed);
    w.decoy_hits.fetch_add(dhits, std::memory_order_relaxed);
}

void TRLMap::PutHashBatchDirect(uint64_t* hashes, size_t n, uint16_t value,
                          const std::string& sstable_id, bool replace,
                          bool append_to_run, bool presorted, bool width_frozen,
                          bool observe_cardinality) {
    PutHashBatchDirectImpl(hashes, n, value, sstable_id, replace, append_to_run,
                          presorted, width_frozen, observe_cardinality, true);
}

void TRLMap::ObserveExternalHashBatch(const uint64_t* hashes, size_t n, uint16_t value) {
    if (!CanGroupExternalHashInsertion())
        throw std::logic_error("external grouping cannot bypass insert delta");
    ObserveDistinctHashes(hashes, n);
    ObserveDuplication(hashes, n, value);
}

void TRLMap::PutObservedExternalHashBatch(uint64_t* hashes, size_t n, uint16_t value) {
    if (!CanGroupExternalHashInsertion())
        throw std::logic_error("external grouping cannot bypass insert delta");
    if (n && value < kTrlMaxValueId)
        value_entries_[value].fetch_add(n, std::memory_order_relaxed);
    PutHashBatchDirectImpl(hashes, n, value, {}, false, false, false, false,
                          false, false);
}

void TRLMap::PutHashBatchDirectImpl(uint64_t* hashes, size_t n, uint16_t value,
                          const std::string& sstable_id, bool replace,
                          bool append_to_run, bool presorted, bool width_frozen,
                          bool observe_cardinality, bool observe_duplication) {
    if (n == 0) return;

    if (observe_cardinality) ObserveDistinctHashes(hashes, n);

    // Duplication observation FIRST: before the in-place radix sort (so the
    // stride walks arrival order) and outside every lock this function takes.
    // Read-only — it probes a DIFFERENT level and mutates nothing here.
    if (observe_duplication) ObserveDuplication(hashes, n, value);

    // Segment appends up front (batch order, same bytes as per-key Puts); the
    // per-key fallback in the section passes an empty sstable_id so nothing
    // doubles.
    if (!sstable_id.empty()) {
        AppendHashesToSegment(hashes, n, sstable_id);
    }

    // BOUNDED read-side sections: the batch runs in slices, each under its
    // OWN RcuReadGuard with routing re-derived from the then-current layout.
    // A single batch-length section held the RCU grace period open for the
    // batch's full duration — measured 45-65s of whole-system zero-IO stall
    // when a flush batch crossed an L0 widen's migration window (every chunk
    // group redirected to the per-key fallback) while
    // RebuildLayoutForConfigs sat in synchronize_rcu waiting for THIS batch.
    // Slicing closes grace periods in milliseconds; the migration completes
    // and later slices return to the dense path on their fresh snapshot.
    // Per-slot stream order is unchanged: each slice prepends at the slot
    // head in array order, so the final head is the batch's last key —
    // exactly the sequential per-key outcome.
    constexpr size_t kSectionKeys = 65536;

    // ── SORTED, CHUNK-ALIGNED SWEEP (arch v2 4d) ────────────────────────────
    // Hash order IS slot order for every bitSpacePower (slot = the hash's top
    // bsp bits), so sorting the batch ONCE lets the slicer below cut sections
    // at CHUNK boundaries: each touched chunk is rebuilt exactly once per
    // call instead of once per 65k arrival-order section. The rebuild is
    // O(occupied slots) per touched chunk REGARDLESS of items landed in it
    // (docs/trlmap_insert_delta.md), so arrival-order sections paid ~550
    // packed-entry copies per inserted key at deep levels (65k hashes spread
    // over ~131k chunks touch ~50k of them); the sorted sweep pays the
    // ~11-copy floor for 8M merge-flip batches and cuts flush batches
    // 4-10x. Sections also get SHORTER RCU guards (fewer chunks each), so
    // the grace-period pressure that forced the 65k cap goes DOWN.
    //
    // Semantics: within one slot, distinct hashes now stack in hash order
    // rather than arrival order. The candidate SET a read collects is
    // unchanged (order only affects probe sequence among same-slot aliases);
    // equal hashes keep arrival order via the stable radix. The caller's
    // array is reordered IN PLACE -- segment bytes were appended above, so
    // the .trl stream keeps arrival order.
    if (!presorted && n > 1) {
        // Flush batches are bounded by the memtable pipeline, not by the
        // compaction relocation gate. Keep the same single auxiliary array,
        // but finish cache-local high-byte groups instead of making eight
        // whole-array passes. Full hash order and all route mutations are
        // unchanged. Compaction's item-independent in-place sorter is separate.
        const std::string sort_subject = "bucket-" + std::to_string(value);
        PhaseTrace sort_trace(sort_subject);
        {
            MmapLargeVector<uint64_t> tmp(
                n, MmapLargeAllocator<uint64_t>("axiom-trl-work"));
            detail::SortFlushHashes(hashes, tmp.data(), n);
        }
        sort_trace.Mark("flush.hash-sort", n * sizeof(uint64_t));
    }
    // Chunk prefix for boundary alignment: chunk index changes exactly when
    // the hash's top (bsp - slotsPerChunkLog2) bits change. Read once from
    // the current layout; a mid-batch layout change only mis-aligns later
    // slice boundaries (a chunk split across two sections is rebuilt twice
    // -- a bounded perf blemish, never a correctness issue: the sections
    // re-derive routing and PutHashBatchSection is order-agnostic).
    unsigned chunk_prefix_bits = 0;
    {
        RcuReadGuard rcu0;
        const Layout& lay0 = *rcu_dereference(layout_);
        uint32_t li0 = 0;
        uint64_t ls0 = 0;
        (void)GlobalSlotForHashAndValueWithLevels(hashes[0], value, lay0.levels,
                                                  &li0, &ls0);
        const uint8_t bsp0 = lay0.levels[li0].cfg.bitSpacePower;
        chunk_prefix_bits = (bsp0 > kTrlSlotsPerChunkLog2)
                                ? static_cast<unsigned>(bsp0 - kTrlSlotsPerChunkLog2)
                                : 0u;
    }
    auto same_chunk_prefix = [chunk_prefix_bits](uint64_t a, uint64_t b) {
        return chunk_prefix_bits == 0 ||
               (a >> (64u - chunk_prefix_bits)) == (b >> (64u - chunk_prefix_bits));
    };
    // Section budget 8x the old cap: the SORTED slice touches ~n/entries-
    // per-chunk chunks (not ~n), so guards stay well under the old worst
    // case even at this size; the boundary extension guarantees no chunk
    // spans two sections.
    const size_t kSweepSliceKeys = 8u * kSectionKeys;
    auto run_slices = [this, value, replace, append_to_run, width_frozen,
                       kSweepSliceKeys, &same_chunk_prefix](
                          uint64_t* h, size_t cnt) {
        size_t done = 0;
        while (done < cnt) {
            size_t take = std::min(kSweepSliceKeys, cnt - done);
            while (done + take < cnt &&
                   same_chunk_prefix(h[done + take - 1], h[done + take]))
                ++take;
            PutHashBatchSection(h + done, take, value, replace, append_to_run,
                                width_frozen);
            done += take;
        }
    };

    // PARALLEL BY ACTUAL CHUNK RANGE. A chunk rebuild is independent of every
    // other -- disjoint bit ranges under per-chunk locks -- and concurrent
    // PutHashBatchSection is already the path 20 flush threads exercise, so this
    // adds no new concurrency contract. Split the sorted stream near its count
    // quartiles, then advance every cut to the next chunk boundary. Besides
    // balancing skewed inputs, this is load-bearing for exact compaction route
    // transfer: those batches already share a six-bit hash prefix, so the old
    // fixed top-two-bit split assigned the ENTIRE batch to one worker and left
    // the other three spans empty.
    //
    // This is the only lever that removes the stall without touching the cost
    // model. Same total work, same memory, same FPR, same read path -- it just
    // stops one thread grinding O(M) while the other cores idle. Measured: 6.73
    // of 8 cores during churn with the device at 571 of ~700 MB/s, and the weak
    // windows are precisely where a single flush thread rebuilds while its writer
    // has nothing queued. Contrast the sweep consolidation, where 4 workers each
    // rebuilt the WHOLE level and contended; partitioning is the opposite.
    //
    // Below the threshold the split's own bookkeeping dominates, so stay serial.
    constexpr size_t kParallelMinKeys = 4u * kSectionKeys;
    // BOUND THE FAN-OUT. Up to num_flush_threads memtable flush workers already
    // run their own rebuild concurrently, so an unconditional 4-way split per call
    // would put ~80 threads on 8 cores -- oversubscription, not parallelism. Worse,
    // the windows this targets show 7.2-7.6 of 8 cores busy: there is barely any
    // idle capacity to harvest, and splitting cannot manufacture it.
    //
    // So split only while few splits are in flight. That makes this help exactly
    // where it should -- the drain and early load, where ONE flush thread's O(M)
    // rebuild is the serial bottleneck and cores really are idle -- and stay out of
    // the way at steady state, where flush concurrency already fills them.
    static std::atomic<int> parallel_inflight{0};
    // MEASURED at 2. Raising to 4 to chase the ~2 cores this split itself freed
    // gave 598.5 MB/s at 5.90 cores against 595.7 at 6.02 -- +0.5%, inside the
    // noise band of a box whose bracketed ceiling drifts 638-750 MB/s. So the idle
    // capacity is NOT harvestable by more index parallelism: fan-out 2 already
    // takes the whole win, and the remaining stall is elsewhere (unoverlapped IO
    // waits -- fsync, WAL group commit, merge-start metadata loads). Kept at 2
    // because more threads for the same throughput is strictly worse.
    constexpr int kMaxParallelSplits = 2;   // <= 6 extra threads total
    bool take_parallel = false;
    if (n >= kParallelMinKeys) {
        int cur = parallel_inflight.load(std::memory_order_relaxed);
        while (cur < kMaxParallelSplits &&
               !parallel_inflight.compare_exchange_weak(cur, cur + 1,
                                                        std::memory_order_acq_rel)) {
        }
        take_parallel = (cur < kMaxParallelSplits);
    }
    if (!take_parallel) {
        run_slices(hashes, n);
        return;
    }
    struct InflightGuard {
        std::atomic<int>& c;
        ~InflightGuard() { c.fetch_sub(1, std::memory_order_acq_rel); }
    } guard{parallel_inflight};
    // No record copies or per-worker workspaces: every worker receives one
    // contiguous span of the caller's array, and the section-local allocations
    // sum to the same O(n) footprint as the serial path.
    std::array<size_t, 5> cuts{0, 0, 0, 0, n};
    for (size_t q = 1; q < 4; ++q) {
        size_t cut = std::max(cuts[q - 1], n * q / 4);
        while (cut < n && cut > 0 &&
               same_chunk_prefix(hashes[cut - 1], hashes[cut])) {
            ++cut;
        }
        cuts[q] = cut;
    }
    std::vector<std::thread> ws;
    ws.reserve(3);
    std::array<std::exception_ptr, 4> failures{};
    // An explicit map owner takes precedence over an unrelated caller scope.
    // Standalone invocations may borrow their caller's owner; matching native
    // jobs remain pinned by this mandatory join.
    IoRetryContext* const retry_context = io_retry_owner_
        ? io_retry_owner_ : current_io_retry_context;
    IoRetryJob* const retry_job = retry_context == current_io_retry_context
        ? current_io_retry_job : nullptr;
    const auto run_lane = [&](size_t q) {
        IoRetryScope retry_scope(retry_context, retry_job);
        DiagnosticScope diagnostic_scope(diagnostics_.context());
        try {
            run_slices(hashes + cuts[q], cuts[q + 1] - cuts[q]);
        } catch (const IoShutdownError& error) {
            // Scalar fallback has released its exact chunk lock and entries
            // pin. Keep all accepted siblings and the borrowed caller array
            // alive until they join. Generic mutation exceptions remain fatal.
            if (retry_context) retry_context->BeginFailure(error.code().value());
            failures[q] = std::current_exception();
        }
    };
    int start_error = 0;
    try {
        for (size_t q = 1; q < 4; ++q) {
            if (cuts[q + 1] == cuts[q]) continue;
            ws.emplace_back(run_lane, q);
        }
    } catch (const std::system_error& error) {
        start_error = error.code().value();
    } catch (const std::bad_alloc&) {
        start_error = ENOMEM;
    }
    if (start_error && retry_context) retry_context->BeginFailure(start_error);
    if (!start_error && cuts[1] > 0) run_lane(0);
    for (auto& t : ws) t.join();
    if (start_error) {
        DiagnosticScope diagnostic_scope(diagnostics_.context());
        FailIoTerminal(start_error, "trl-insert-worker-start", retry_context);
    }
    for (const auto& failure : failures)
        if (failure) std::rethrow_exception(failure);
}

// One slice: the snapshot is immutable within the section (only
// mig->old_chunk_valid flips 1->0), the same guarantee the per-key insert
// relies on. Route every hash, then process chunk groups under their locks.
void TRLMap::PutHashBatchSection(uint64_t* hashes, size_t n, uint16_t value,
                                 bool replace, bool append_to_run,
                                 bool width_frozen) {
    FlushBatchSectionStats stats;
    PutHashBatchSectionImpl(hashes, n, value, replace, append_to_run,
                           width_frozen, &stats);
    if (PhaseTrace::Enabled() &&
        (stats.dense_records != 0 || stats.legacy_deferred_records != 0)) {
        LogDiagnostic(axiom::LogLevel::Info, "routing", [&](std::ostream& log) {
            axiom::DiagnosticPrintf(log,
                "[axiom-flush-lazy-batch] value=%u records=%zu dense_chunks=%llu "
                "dense_records=%llu budget_refused_records=%llu legacy_deferred_records=%llu "
                "max_replacement_bytes=%llu max_credit_bytes=%llu\n",
                static_cast<unsigned>(value), n,
                static_cast<unsigned long long>(stats.dense_chunks),
                static_cast<unsigned long long>(stats.dense_records),
                static_cast<unsigned long long>(stats.budget_refused_records),
                static_cast<unsigned long long>(stats.legacy_deferred_records),
                static_cast<unsigned long long>(stats.max_replacement_bytes),
                static_cast<unsigned long long>(stats.max_credit_bytes));
        });
    }
}

TRLMap::LevelWriterGuard TRLMap::RegisterLevelWriterWidthFrozen(uint16_t value) {
    uint32_t level;
    {
        RcuReadGuard rcu;
        level = LevelForValue(rcu_dereference(layout_)->levels, value);
    }
    // Shared width admission keeps this value's level identity stable; appends
    // do not renumber existing levels. Do not retain the lookup's RCU section
    // while waiting: an encoding-only empty-level birth closes this gate and
    // waits for readers before reopening it. The caller takes its mutation
    // snapshot AFTER registration, including any birth completed during wait.
    return LevelWriterGuard(level < kTrlMaxLevels ? &level_writers_[level] : nullptr);
}

void TRLMap::PutHashBatchSectionImpl(uint64_t* hashes, size_t n, uint16_t value,
                                    bool replace, bool append_to_run,
                                    bool width_frozen,
                                    FlushBatchSectionStats* stats) {
    if (n == 0) return;
    std::shared_lock<std::shared_mutex> freeze;
    if (!width_frozen)
        freeze = std::shared_lock<std::shared_mutex>(width_freeze_);
    // Unhandled migration-redirected keys are NOT inserted per-key under the
    // section guard: a section spans up to ~half a million keys, and such inserts
    // under one RCU read section starve a concurrent migration's
    // synchronize_rcu (measured: governor widen held widen_mutex_ waiting on
    // the grace period, every flush convoyed at NotifyBucketCreated, writers
    // stalled at the L0 id gate 190s+). Funded, authoritative lazy children now
    // use the same dense rebuild as live chunks; the remainder is collected
    // here and inserted after the guard drops, in bounded re-guarded groups.
    MmapLargeVector<uint64_t> deferred(
        MmapLargeAllocator<uint64_t>("axiom-trl-work"));
    {
    auto wguard = RegisterLevelWriterWidthFrozen(value);
    RcuReadGuard rcu;
    const Layout& lay = *rcu_dereference(layout_);

    // Route the first hash to pin down the (single) level for this value; all
    // hashes share it because routing by value is hash-independent.
    uint32_t levelIdx = 0;
    uint64_t localSlot = 0;
    (void)GlobalSlotForHashAndValueWithLevels(hashes[0], value, lay.levels, &levelIdx, &localSlot);
    const LevelState& st = lay.levels[levelIdx];
    const MigrationState* mig = MigrationForLevel(lay, levelIdx);
    // Registration preceded this snapshot and every chunk_segs load. A
    // releaser therefore sees the writer or completed its detach before entry.
    if (value < st.cfg.valueMin || value > st.cfg.valueMax) {
        LogDiagnostic(axiom::LogLevel::Info, "routing", [&](std::ostream& log) {
            axiom::DiagnosticPrintf(log,
                         "[trlmap] PutHashBatch unroutable value=%u routed-level=%u "
                         "range=%u..%u levels=%zu migrating=%d modified=%u\n",
                         static_cast<unsigned>(value), levelIdx,
                         static_cast<unsigned>(st.cfg.valueMin),
                         static_cast<unsigned>(st.cfg.valueMax), lay.levels.size(),
                         mig != nullptr ? 1 : 0,
                         mig != nullptr ? mig->modified_level : UINT32_MAX);
        });
        for (size_t debug_li = 0; debug_li < lay.levels.size(); ++debug_li) {
            LogDiagnostic(axiom::LogLevel::Info, "routing", [&](std::ostream& log) {
                axiom::DiagnosticPrintf(log, "[trlmap]   level=%zu range=%u..%u bsp=%u\n",
                             debug_li,
                             static_cast<unsigned>(lay.levels[debug_li].cfg.valueMin),
                             static_cast<unsigned>(lay.levels[debug_li].cfg.valueMax),
                             static_cast<unsigned>(
                                 lay.levels[debug_li].cfg.bitSpacePower));
            });
        }
        throw std::invalid_argument("TRLMap: PutHashBatch value out of routed level range");
    }
    // One common locked rebuild for live and already-authoritative staged
    // chunks. The caller owns routing, attachment and the exact physical lock.
    // A nonzero budget is used only for ordinary staged prepend insertion.
    int rebuild_error = 0;
    auto rebuild_chunk = [&](const LevelState& st, uint64_t cidx,
                             size_t g, size_t ge, uint64_t budget) {
    const size_t m = ge - g;
    const uint8_t bitSpacePower = st.cfg.bitSpacePower;
    const uint8_t lookaheadBits = st.cfg.lookaheadBits;
    const uint8_t valueBits = st.cfg.valueBits;
    const uint32_t bitsPerEntry = st.bitsPerEntry;
    const detail::PackedRouteRunCopyLayout run_copy_layout(bitsPerEntry);
    // Entry encoding matches the per-key insert exactly: the stored value is
    // LEVEL-LOCAL (value - valueMin, truncated to the field), and the stored
    // lookahead is this value's registry width w — the TOP w bits of the
    // extraction, right-aligned in the field (high bits zero). Both read from
    // this RCU snapshot, same as per-key. (Getting either wrong is silent
    // corruption: raw values made compaction's removals miss -> 1.67M ghost
    // entries and a doubled FPR at 5M, caught by the entries==disk-KV
    // invariant.)
    const uint64_t localValue =
        static_cast<uint64_t>(value - st.cfg.valueMin) &
        ((valueBits >= 64) ? ~0ULL : ((1ULL << valueBits) - 1ULL));
    const uint8_t w_ins = std::min<uint8_t>(
        st.value_widths[static_cast<size_t>(value - st.cfg.valueMin)],
        st.cfg.lookaheadBits);   // never exceed the field (negative-shift UB)

    // All hashes share one value → one level (routing is value-driven, not
    // hash-driven), and PutHashBatchDirect has already sorted the source hash
    // array. Numeric hash order is also (chunk, slot) order because both are
    // consecutive pieces of the hash's leading bit-space prefix. Derive those
    // fields directly from the source hash when needed: retaining chunk, slot,
    // and lookahead in a 24-byte BatchItem duplicated information already in
    // the 8-byte source array and made flush scratch scale by another 24 B/key.
    const uint64_t routeBase = st.baseSlot;
    auto slot_for = [&](size_t i) {
        const uint64_t local =
            (bitSpacePower == 0) ? 0 : (hashes[i] >> (64 - bitSpacePower));
        return routeBase + local;
    };
    auto bit_for = [&](size_t i) {
        return static_cast<uint32_t>(
            TrlSlotBitOffsetInChunk(slot_for(i)));
    };
    auto lookahead_for = [&](size_t i) {
        return ExtractLookahead(hashes[i], bitSpacePower, lookaheadBits,
                                lookaheadConsumed_);
    };

        Chunk& chunk = LevelChunkAt(st, cidx);
        // REPLACE MODE (in-place generation rebuild). Clearing the bitmap here makes every
        // `oldOccupied` test below false, so the existing two-cursor emit degenerates to
        // "empty chunk + new items" -- a full rebuild of this chunk from the merge's hashes,
        // reusing the runend/bitmap logic verbatim rather than duplicating it.
        //
        // WHY THIS EXISTS. Keeping a generation's entries in place preserves the K they were
        // BORN with (bsp_initial + w_initial); widening is K-neutral (the promoted bit moves
        // from the lookahead field into the slot index), so a relabeled level never recovers
        // the bits. MEASURED: 3.50x worse mean spurious candidates than the control path,
        // which gets full width for free by re-inserting at the final geometry. Re-witnessing
        // every key here rewrites its lookahead at full width for the CURRENT bsp, which is
        // the only way to refill what the widen borrowed -- and replacing (rather than
        // merging) is also what collapses the superseded duplicates.
        //
        // Safe against concurrent readers: the swap happens under this chunk's lock, and the
        // merge's inputs are still on disk, so a reader sees either the old content (naming
        // the old run) or the new (naming the registered output) -- never a gap.
        // FIRST TOUCH ONLY -- see BeginReplaceEpoch. Later batches in the same merge merge
        // into what this one rebuilt.
        const bool do_replace = replace && ClaimChunkForReplace(cidx);
        const uint32_t ec = do_replace ? 0u : chunk.elementCount;
        if (m > UINT32_MAX - ec) {
            LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
                axiom::DiagnosticPrintf(log, "[trlmap] FATAL batch chunk population overflow\n");
            });
            std::abort();
        }
        const uint32_t newCount = ec + static_cast<uint32_t>(m);
        const size_t newHeap = HeapAllocationSize(newCount, bitsPerEntry);
        if (budget != 0) {
            const uint64_t block = TrlEntriesRequestBlockSize(newHeap);
            const uint64_t handle = TrlEntriesHandleSlotBytes();
            if (block > budget || handle > budget - block) {
                stats->budget_refused_records += m;
                return false;
            }
            stats->max_replacement_bytes = std::max(
                stats->max_replacement_bytes, block + handle);
            stats->max_credit_bytes = std::max(stats->max_credit_bytes, budget);
        }
        const uint64_t newHandle = TrlEntriesAlloc(newHeap);
        if (newHandle == 0) {
            // Ordinary insertion can fall back to scalar allocation with the
            // old chunk intact. A claimed replacement cannot replay as scalar
            // insertion: retain its old authority and fail after unlocking.
            if (do_replace) rebuild_error = ENOMEM;
            return false;
        }
        if (do_replace) chunk.bitmap.fill(0);
        uint8_t* dst = PinEntries(newHandle);
        // No full-buffer memset: the emit below overwrites every bit of
        // [0, newCount*bpe) via PackBits / CopyBitsAcross (both bit-overwriting,
        // not OR-into-zeroed), and bytes past the last entry are padding that
        // GetByHash's fast-scan never reads (it bounds at CalculateAllocationSize
        // = ceil(usedBits/8)). Only the final used byte's high bits (above the
        // last entry) are left untouched by the emit and DO get read by the
        // fast-scan's continuation popcount — those are zeroed after the emit.
        // Replaces an O(newHeap) memset per rebuild (hundreds of chunks/flush).

        const uint8_t* src = nullptr;
        // Replace mode never reads the old stream (the cleared bitmap means the emit never
        // visits an old run), so do not pin it.
        if (!do_replace && chunk.entries_handle != 0) src = PinEntries(chunk.entries_handle);

        // Two-cursor emit over slots in ascending order: `oldSlotBit` walks the
        // bitmap's set bits (each owning a run in the old stream, runend marked
        // by continuation=1), `ni` walks the new items (bitOff ascending).
        uint32_t srcEntry = 0;   // next entry index in the old stream
        uint32_t dstEntry = 0;   // next entry index in the new stream
        size_t ni = g;
        // Adjacent fields fit one bounded word store in the usual geometry.
        // Wide entries retain the field-wise encoder; construct the combined
        // word only when its shifts fit, including a zero-width value field.
        const uint64_t laMask =
            (lookaheadBits == 0) ? 0ULL
                                 : ((lookaheadBits >= 64) ? ~0ULL
                                                          : ((1ULL << lookaheadBits) - 1ULL));
        const uint64_t valMask =
            (valueBits >= 64) ? ~0ULL : ((1ULL << valueBits) - 1ULL);
        auto emit = [&, laMask, valMask](uint64_t cont, uint64_t laBits, uint64_t val) {
            const size_t bo = static_cast<size_t>(dstEntry) * bitsPerEntry;
            if (bitsPerEntry <= 64) {
                const uint64_t packed = (cont & 1ULL)
                    | ((laBits & laMask) << 1)
                    | (valueBits == 0 ? 0ULL
                        : ((val & valMask) << (1 + lookaheadBits)));
                detail::StorePackedRouteWord(dst, bo, packed, bitsPerEntry);
            } else {
                PackBits(dst, bo, cont, 1);
                PackBits(dst, bo + 1, laBits, lookaheadBits);
                PackBits(dst, bo + 1 + lookaheadBits, val, valueBits);
            }
            ++dstEntry;
        };

        // This loop walks every slot of every touched chunk, and it was 25% of
        // ALL process cpu at steady state (perf annotate: `cmp $0x400` against
        // kTrlSlotsPerChunk, with movzbl byte loads and shr $0x3 addressing
        // dominating). Reloading one bitmap BYTE per slot -- ~67M loads per L2
        // rebuild -- was pure overhead: hoist to one 64-bit load per 64 slots and
        // test with a register shift. The body sets the current slot's bitmap bit,
        // so the cached word is mirrored on that write to stay coherent for the
        // remaining slots of the word.
        // NOTE this does not address the deeper cost: the walk is O(chunk)
        // regardless of how many items land in it. See docs/trlmap_insert_delta.md.
        uint64_t bmWord = 0;
        uint32_t bmWordIdx = UINT32_MAX;
        auto loadWord = [&](uint32_t sb) {
            const uint32_t w = sb >> 6;
            if (w != bmWordIdx) {
                std::memcpy(&bmWord, &chunk.bitmap[w * 8], sizeof(bmWord));
                bmWordIdx = w;
            }
        };
        if (!append_to_run) {
            // Only newcomer slots change. Coalesce intervening resident runs
            // into one packed interval, discovering their runends and copying
            // with the same bounded word loads. This replaces the per-entry
            // runend scan followed by a second copy pass. No per-key workspace
            // or additional chunk allocation is needed; publication below is
            // still the single original locked chunk swap.
            uint32_t old_slot_cursor = 0;
            auto count_old_runs_before = [&](uint32_t end_slot) {
                uint32_t count = 0;
                uint32_t slot = old_slot_cursor;
                while (slot < end_slot) {
                    const uint32_t word_idx = slot >> 6;
                    uint64_t word = 0;
                    std::memcpy(&word, &chunk.bitmap[word_idx * 8], sizeof(word));
                    word &= ~uint64_t{0} << (slot & 63u);
                    const uint32_t word_end = std::min<uint32_t>(
                        end_slot, (word_idx + 1u) << 6);
                    const uint32_t end_bit = word_end & 63u;
                    if (end_bit != 0)
                        word &= (uint64_t{1} << end_bit) - 1u;
                    count += static_cast<uint32_t>(__builtin_popcountll(word));
                    slot = word_end;
                }
                old_slot_cursor = end_slot;
                return count;
            };
            auto copy_old_runs = [&](uint32_t run_count, uint32_t slot_bit) {
                if (run_count == 0) return;
                const uint32_t run_begin = srcEntry;
                uint32_t completed = 0;
                if (run_copy_layout.supported()) {
                    const auto span = detail::CopyPackedRouteRuns(
                        dst, static_cast<size_t>(dstEntry) * bitsPerEntry,
                        src, static_cast<size_t>(srcEntry) * bitsPerEntry,
                        ec - srcEntry, run_count, run_copy_layout);
                    srcEntry += span.entries;
                    completed = span.runends;
                } else {
                    while (srcEntry < ec && completed < run_count) {
                        completed += static_cast<uint32_t>(UnpackBits(
                            src, static_cast<size_t>(srcEntry) * bitsPerEntry, 1));
                        ++srcEntry;
                    }
                }
                if (completed != run_count) {
                    LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
                        axiom::DiagnosticPrintf(log,
                            "[trlmap] FATAL batch insertion interval underrun "
                            "chunk=%llu slot=%u wanted-runs=%u found=%u old=%u\n",
                            static_cast<unsigned long long>(cidx), slot_bit,
                            run_count, completed, ec);
                    });
                    std::abort();
                }
                const uint32_t copied = srcEntry - run_begin;
                if (!run_copy_layout.supported())
                    CopyBitsAcross(dst, static_cast<size_t>(dstEntry) * bitsPerEntry,
                                   src, static_cast<size_t>(run_begin) * bitsPerEntry,
                                   static_cast<size_t>(copied) * bitsPerEntry);
                dstEntry += copied;
            };

            while (ni < ge) {
                const uint32_t slotBit = bit_for(ni);
                copy_old_runs(count_old_runs_before(slotBit), slotBit);
                loadWord(slotBit);
                const bool oldOccupied = ((bmWord >> (slotBit & 63u)) & 1u) != 0;
                size_t ne = ni;
                while (ne < ge && bit_for(ne) == slotBit) ++ne;
                // Later sorted newcomers go first. An existing run retains
                // its sole runend; otherwise the earliest newcomer owns it.
                for (size_t k = ne; k > ni; --k) {
                    const uint64_t laStored = lookaheadBits > 0
                        ? lookahead_for(k - 1) >> (lookaheadBits - w_ins) : 0;
                    emit(!oldOccupied && k - 1 == ni ? 1u : 0u,
                         laStored, localValue);
                }
                if (oldOccupied) {
                    copy_old_runs(1, slotBit);
                } else {
                    chunk.bitmap[slotBit / 8] |=
                        static_cast<uint8_t>(1u << (slotBit % 8));
                    bmWord |= uint64_t{1} << (slotBit & 63u);
                }
                // Exclude this slot from later resident popcounts, including
                // a bitmap bit just created by this batch or replace epoch.
                old_slot_cursor = slotBit + 1u;
                ni = ne;
            }
            copy_old_runs(count_old_runs_before(kTrlSlotsPerChunk),
                          kTrlSlotsPerChunk);
        } else for (uint32_t slotBit = 0; slotBit < kTrlSlotsPerChunk; ++slotBit) {
            // VISIT ONLY SLOTS THAT CAN DO WORK. The body is a no-op unless the
            // slot owns a run (bitmap bit set) or receives a batch item. At
            // target fill the level holds ~0.7 entries/slot and ~1.33 entries per
            // run, so only ~0.53 bitmap bits per slot are set -- ~47% of the 1024
            // iterations per touched chunk did nothing but a load, shift, mask and
            // two branches. Step set bits with ctz over 64-bit bitmap words,
            // merged against the already slot-sorted item list.
            //
            // Pure iteration-order change: every slot the old loop would have
            // acted on is still visited, in the same ascending order, with the
            // same slotBit semantics. Slots skipped are exactly those the old
            // loop reached and `continue`d.
            {
                const uint32_t nextNew =
                    (ni < ge) ? bit_for(ni) : kTrlSlotsPerChunk;
                while (slotBit < nextNew && slotBit < kTrlSlotsPerChunk) {
                    loadWord(slotBit);
                    const uint64_t rem = bmWord >> (slotBit & 63u);
                    if (rem != 0) {
                        slotBit += static_cast<uint32_t>(__builtin_ctzll(rem));
                        break;
                    }
                    slotBit = (bmWordIdx + 1u) << 6;   // no set bits left in word
                }
                if (slotBit > nextNew) slotBit = nextNew;   // item comes first
                if (slotBit >= kTrlSlotsPerChunk) break;
            }
            loadWord(slotBit);
            const bool oldOccupied = (bmWord >> (slotBit & 63u)) & 1ULL;
            const bool hasNew = ni < ge && bit_for(ni) == slotBit;
            if (!oldOccupied && !hasNew) continue;

            // Relabel-transition newcomer insertion: preserve the generation
            // frontier encoded by run order. Every unretired old-width entry
            // stays at the front; every newly witnessed full-width entry is
            // appended at the tail. RefreshRoutesByHashBatch consumes from
            // the front and appends its replacement atomically, so no side
            // bitmap is needed to distinguish generations.
            if (append_to_run && hasNew) {
                size_t ne = ni;
                while (ne < ge && bit_for(ne) == slotBit) ++ne;
                if (oldOccupied) {
                    const uint32_t runStartSrc = srcEntry;
                    bool runDone = false;
                    while (srcEntry < ec) {
                        const size_t sbo = static_cast<size_t>(srcEntry) * bitsPerEntry;
                        const uint64_t cont = UnpackBits(src, sbo, 1);
                        ++srcEntry;
                        if (cont == 1) { runDone = true; break; }
                    }
                    if (!runDone) {
                        LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
                            axiom::DiagnosticPrintf(log,
                                         "[trlmap] FATAL append insert old-stream underrun "
                                         "chunk=%llu slot=%u ec=%u\n",
                                         static_cast<unsigned long long>(cidx), slotBit, ec);
                        });
                        std::abort();
                    }
                    const uint32_t nOld = srcEntry - runStartSrc;
                    CopyBitsAcross(dst, static_cast<size_t>(dstEntry) * bitsPerEntry,
                                   src, static_cast<size_t>(runStartSrc) * bitsPerEntry,
                                   static_cast<size_t>(nOld) * bitsPerEntry);
                    // The old runend is now interior; the last appended item
                    // becomes the sole runend.
                    const size_t oldEndBo =
                        static_cast<size_t>(dstEntry + nOld - 1) * bitsPerEntry;
                    PackBits(dst, oldEndBo, 0, 1);
                    dstEntry += nOld;
                } else {
                    chunk.bitmap[slotBit / 8] |=
                        static_cast<uint8_t>(1U << (slotBit % 8));
                    if (bmWordIdx == (slotBit >> 6))
                        bmWord |= (1ULL << (slotBit & 63u));
                }
                // Arrival order at the suffix is stable. Only the final item
                // terminates the combined run.
                for (size_t k = ni; k < ne; ++k) {
                    const uint64_t laStored = lookaheadBits > 0
                        ? (lookahead_for(k) >> (lookaheadBits - w_ins)) : 0;
                    emit(k + 1 == ne ? 1u : 0u, laStored, localValue);
                }
                ni = ne;
                continue;
            }

            // New items for this slot, reversed (later Put sits closer to the
            // run head). If the slot had no old run, the FIRST-batched item is
            // the run end and carries continuation=1.
            if (hasNew) {
                size_t ne = ni;
                while (ne < ge && bit_for(ne) == slotBit) ++ne;
                for (size_t k = ne; k > ni; --k) {
                    const bool isRunEnd = !oldOccupied && (k - 1 == ni);
                    const uint64_t laStored =
                        lookaheadBits > 0
                            ? (lookahead_for(k - 1) >>
                               (lookaheadBits - w_ins))
                            : 0;
                    emit(isRunEnd ? 1u : 0u, laStored, localValue);
                }
                ni = ne;
                if (!oldOccupied) {
                    chunk.bitmap[slotBit / 8] |=
                        static_cast<uint8_t>(1U << (slotBit % 8));
                    if (bmWordIdx == (slotBit >> 6))
                        bmWord |= (1ULL << (slotBit & 63u));   // cache coherent
                }
            }
            // Old run copied verbatim (interior continuation=0, runend=1 —
            // both preserved by a bit-block copy). Scan continuation bits to
            // find the runend (one 1-bit unpack per entry), then move the whole
            // run in a single CopyBitsAcross instead of Unpack×3+Pack×3 per
            // entry — the hot path in the load-CPU profile.
            if (oldOccupied) {
                const uint32_t runStartSrc = srcEntry;
                bool runDone = false;
                while (srcEntry < ec) {
                    const size_t sbo = static_cast<size_t>(srcEntry) * bitsPerEntry;
                    const uint64_t cont = UnpackBits(src, sbo, 1);
                    ++srcEntry;
                    if (cont == 1) { runDone = true; break; }
                }
                if (!runDone) {
                    // STRUCTURAL SKEW: this slot's bitmap bit has no runend left in the
                    // old stream. Abort HERE, at the first one, with the shape of the
                    // damage.
                    //
                    // The previous version printed and continued. That was actively
                    // misleading: once the first underrun consumes the stream tail,
                    // every later occupied slot underruns too, so one fault produced 86
                    // identical lines and the eventual conservation FATAL reported
                    // "old=976 batch=318 emitted=1293" -- a deficit of ONE entry, which
                    // reads like an off-by-one when the real damage is ~86 bitmap bits
                    // with no runs behind them. The first underrun is the fault site;
                    // everything after it is an echo.
                    //
                    // popcount(bitmap) vs continuation-ones is the same invariant
                    // AXIOM_TRLMAP_VALIDATE checks, recomputed here so the shape is on
                    // record even when validation is off (it is off by default).
                    uint32_t bitmapOnes = 0;
                    for (size_t bi = 0; bi < axiom::kTrlChunkBitmapBytes; ++bi)
                        bitmapOnes += static_cast<uint32_t>(__builtin_popcount(chunk.bitmap[bi]));
                    uint32_t contOnes = 0;
                    for (uint32_t j = 0; j < ec; ++j)
                        contOnes += static_cast<uint32_t>(
                            UnpackBits(src, static_cast<size_t>(j) * bitsPerEntry, 1));
                    LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
                        axiom::DiagnosticPrintf(log,
                                     "[trlmap] FATAL PutHashBatch old-stream underrun: chunk=%llu "
                                     "level=%zu slot=%u srcEntry=%u runStart=%u ec=%u batch=%zu "
                                     "bitmapOnes=%u contOnes=%u skew=%d emittedSoFar=%u\n",
                                     static_cast<unsigned long long>(cidx),
                                     static_cast<size_t>(levelIdx), slotBit, srcEntry,
                                     runStartSrc, ec, m, bitmapOnes, contOnes,
                                     static_cast<int>(bitmapOnes) - static_cast<int>(contOnes),
                                     dstEntry);
                    });
                    LogDiagnostic(axiom::LogLevel::Info, "routing", [&](std::ostream& log) {
                        axiom::DiagnosticPrintf(log,
                                     "[trlmap] rerun with AXIOM_TRLMAP_VALIDATE=1 to name the "
                                     "mutation that created the skew\n");
                    });
                    std::abort();
                } else {
                    const uint32_t nOld = srcEntry - runStartSrc;
                    CopyBitsAcross(dst, static_cast<size_t>(dstEntry) * bitsPerEntry,
                                   src, static_cast<size_t>(runStartSrc) * bitsPerEntry,
                                   static_cast<size_t>(nOld) * bitsPerEntry);
                    dstEntry += nOld;
                }
            }
        }

        // Zero exactly the region the fast-scan READS but the emit did NOT
        // write, and no more: [dstEntry*bpe, CalculateAllocationSize(dstEntry)*8).
        // CalculateAllocationSize rounds the element count up to a multiple of 4,
        // so up to 3 slack entry slots past the last entry fall inside the
        // fast-scan's read extent — their continuation bits MUST read 0 or
        // GetByHash's popcount-indexed run location shifts (silent read miss).
        // Everything below usedBits was overwritten by the emit (PackBits /
        // CopyBitsAcross are bit-overwriting), and bytes past the read extent
        // are never read. This replaces the O(newHeap) memset with an O(1) tail
        // zero (bpe*3 bits ~ a handful of bytes).
        {
            const size_t usedBits = static_cast<size_t>(dstEntry) * bitsPerEntry;
            const size_t readBytes = CalculateAllocationSize(dstEntry, bitsPerEntry);
            const size_t usedBytesCeil = (usedBits + 7) / 8;
            if ((usedBits & 7) != 0) {
                dst[usedBits >> 3] &= static_cast<uint8_t>((1u << (usedBits & 7)) - 1);
            }
            if (readBytes > usedBytesCeil) {
                std::memset(dst + usedBytesCeil, 0, readBytes - usedBytesCeil);
            }
        }

        if (src != nullptr) ReleaseEntries(chunk.entries_handle);
        ReleaseEntries(newHandle);
        // Conservation: the merge-rebuild must emit EXACTLY the old entries
        // plus the batch — a silent drop here is permanent route loss (reads
        // miss forever). Abort loudly with forensics instead.
        if (dstEntry != newCount) {
            LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
                log << "[trlmap] FATAL insert-rebuild dropped entries: chunk=" << cidx
                          << " old=" << ec << " batch=" << m << " emitted=" << dstEntry
                          << " level=" << levelIdx << std::endl;
            });
            std::abort();
        }
        const uint64_t oldHandle = chunk.entries_handle;
        TrlStoreEntriesHandle(chunk, newHandle);
        TrlChunkSetEntriesCapacity(chunk, newHeap);
        TrlStoreElementCount(chunk, dstEntry);
        if (oldHandle != 0) TrlEntriesFree(oldHandle);
        // Structure check: runends must equal set bitmap bits, or run
        // location (popcount-indexed) shifts for every later slot in the
        // chunk and reads permanently miss (measured: the ft4 route-loss).
        if (!ValidateChunkLocked(chunk, bitsPerEntry, "put-batch-post", cidx, diagnostics_.context())) {
            std::abort();
        }
        return true;
    };

    auto chunk_for = [&](size_t i) {
        const uint64_t slot = st.cfg.bitSpacePower == 0 ? 0
            : hashes[i] >> (64 - st.cfg.bitSpacePower);
        return TrlSlotChunkIndex(st.baseSlot + slot);
    };
    size_t g = 0;
    uint64_t inserted = 0;
    try {
    while (g < n) {
        size_t ge = g + 1;
        const uint64_t cidx = chunk_for(g);
        while (ge < n && chunk_for(ge) == cidx) ++ge;
        bool redirected = MigrationTracks(lay, mig, cidx) &&
                          MigrationAuthority(lay, mig, cidx) == 0;
        if (!redirected) {
            LockLayoutChunk(lay, cidx);
            if (MigrationTracks(lay, mig, cidx) && MigrationAuthority(lay, mig, cidx) == 0) {
                UnlockLayoutChunk(lay, cidx);
                redirected = true;
            }
        }
        if (redirected) {
            size_t consumed = g;
            // Authority is monotone 1->0. This RCU snapshot keeps the staging
            // namespace alive; the existing section freeze pins its widths.
            // Never migrate a parent here or mix old/staged encodings.
            if (!replace && !append_to_run && mig->lazy_regeneration_widen &&
                deferred.capacity() == 0 && n <= UINT64_MAX / sizeof(uint64_t)) {
                uint32_t staged_index = 0;
                uint64_t staged_slot = 0;
                (void)GlobalSlotForHashAndValueWithLevels(
                    hashes[g], value, mig->staging_levels,
                    &staged_index, &staged_slot);
                if (staged_index == levelIdx &&
                    staged_index < mig->staging_levels.size()) {
                    const auto& target = mig->staging_levels[staged_index];
                    if (value >= target.cfg.valueMin && value <= target.cfg.valueMax &&
                        target.cfg.bitSpacePower >= st.cfg.bitSpacePower) {
                        // Lend this section's existing deferred-hash allowance,
                        // not just one parent's newcomer bytes. A sparse first
                        // parent must not force every later group to go scalar
                        // when its replacement fits the same 8n bound. Sorted
                        // parallel sections own disjoint spans; their credits
                        // sum to at most the original batch's 8N allowance.
                        const uint64_t credit =
                            static_cast<uint64_t>(n) * sizeof(uint64_t);
                        auto child_for = [&](size_t i) {
                            const uint64_t local = target.cfg.bitSpacePower == 0 ? 0
                                : hashes[i] >> (64 - target.cfg.bitSpacePower);
                            return TrlSlotChunkIndex(target.baseSlot + local);
                        };
                        while (consumed < ge) {
                            const uint64_t child = child_for(consumed);
                            size_t child_end = consumed + 1;
                            while (child_end < ge && child_for(child_end) == child)
                                ++child_end;
                            LockLevelChunk(target, child);
                            // Missing segments and an unfundable replacement
                            // leave every remaining hash on the legacy path.
                            // Do not add topology allocations to this credit.
                            const bool attached = LevelChunkSegmentAttached(target, child);
                            const bool done = attached &&
                                rebuild_chunk(target, child, consumed, child_end, credit);
                            UnlockLevelChunk(target, child);
                            if (!done) break;
                            ++stats->dense_chunks;
                            stats->dense_records += child_end - consumed;
                            inserted += child_end - consumed;
                            consumed = child_end;
                        }
                    }
                }
            }
            // This section already permits a deferred hash array for its n
            // inputs (at least 8n bytes when all redirect). Dense processing
            // substitutes at most one charged replacement: rebuild_chunk
            // releases both pins and frees the old entries handle before it
            // returns. RCU retains the shared table namespace, not an old
            // entries-handle image. Only then may fallback allocate deferred;
            // once it does, dense staging stays disabled for this section.
            // No deferred backing and staged replacement overlap, new hash copy,
            // topology allocation, or change to the migration drain budget.
            for (size_t i = consumed; i < ge; ++i) deferred.push_back(hashes[i]);
            stats->legacy_deferred_records += ge - consumed;
            g = ge;
            continue;
        }
        if (!LayoutChunkSegmentAttached(lay, cidx) &&
            EnsureSegment(lay, cidx) == nullptr) {
            LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
                axiom::DiagnosticPrintf(log, "[trlmap] FATAL: cannot attach segment for chunk %llu\n",
                             static_cast<unsigned long long>(cidx));
            });
            std::abort();
        }
        const bool done = rebuild_chunk(st, cidx, g, ge, 0);
        UnlockLayoutChunk(lay, cidx);
        if (rebuild_error) {
            DiagnosticScope diagnostic_scope(diagnostics_.context());
            FailIoTerminal(rebuild_error, "trl-replace-allocation", io_retry_owner_);
        }
        if (done) inserted += ge - g;
        else {
            for (size_t i = g; i < ge; ++i)
                InsertFromHash(hashes[i], value, /*appendToLog=*/false);
        }
        g = ge;
    }
    } catch (const IoShutdownError&) {
        // Earlier dense groups already published their packed routes. Scalar
        // fallbacks self-count only successful inserts; settle just the dense
        // groups before propagating their later allocation failure.
        if (inserted > 0)
            level_packed_entry_counts_[levelIdx].fetch_add(inserted, std::memory_order_relaxed);
        throw;
    }
    if (inserted > 0) {
        level_packed_entry_counts_[levelIdx].fetch_add(inserted, std::memory_order_relaxed);
    }
    }  // section guard released

    // Redirected remainder: bounded groups, one fresh guard each, so grace
    // periods complete between groups. Once the migration publishes, the
    // remaining keys route to the NEW live layout and stop being redirected
    // at all. InsertFromHash self-counts, so no counter bookkeeping here.
    size_t di = 0;
    while (di < deferred.size()) {
        RcuReadGuard rcu;
        const size_t de = std::min(di + 1024, deferred.size());
        for (; di < de; ++di) {
            InsertFromHash(deferred[di], value, /*appendToLog=*/false);
        }
    }
}

void TRLMap::PutPublishedHashBatchWidthFrozen(
    const uint64_t* hashes, const uint8_t* retained_actions, size_t n,
    size_t insert_count, uint16_t value, bool append_to_run,
    PublishedChunkLockStats* lock_stats, bool allow_fused_lazy_split) {
    if (insert_count == 0) return;
    if (hashes == nullptr || n == 0 || insert_count > n) {
        LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
            axiom::DiagnosticPrintf(log,
                         "[trlmap] FATAL invalid published destination insertion\n");
        });
        std::abort();
    }
#ifndef NDEBUG
    if (!std::is_sorted(hashes, hashes + n)) {
        LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
            axiom::DiagnosticPrintf(log,
                         "[trlmap] FATAL unsorted published destination stream\n");
        });
        std::abort();
    }
#endif

    ObservePublishedInsertionDuplication(
        hashes, retained_actions, n, insert_count, value);

    auto writer = RegisterLevelWriterWidthFrozen(value);
    RcuReadGuard rcu;
    const Layout& lay = *rcu_dereference(layout_);
    if (HasEagerMigrations(lay)) {
        LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
            axiom::DiagnosticPrintf(log,
                         "[trlmap] FATAL published destination insertion saw migration\n");
        });
        std::abort();
    }

    uint32_t level_idx = 0;
    uint64_t ignored_slot = 0;
    (void)GlobalSlotForHashAndValueWithLevels(
        hashes[0], value, lay.levels, &level_idx, &ignored_slot);
    const bool use_staging =
        MigrationForLevel(lay, level_idx) != nullptr && MigrationForLevel(lay, level_idx)->lazy_regeneration_widen &&
        MigrationForLevel(lay, level_idx)->modified_level == level_idx;
    const bool try_fused_split = use_staging && allow_fused_lazy_split &&
        retained_actions == nullptr &&
        MigrationForLevel(lay, level_idx)->staging_levels[level_idx].cfg.bitSpacePower ==
            lay.levels[level_idx].cfg.bitSpacePower + 1u;
    if (use_staging && !try_fused_split) {
        PrepareLazyWidenParentsForHashesWidthFrozen(
            lay, level_idx, hashes, n);
    }
    const LevelState& st = use_staging
        ? MigrationForLevel(lay, level_idx)->staging_levels[level_idx] : lay.levels[level_idx];
    if (value < st.cfg.valueMin || value > st.cfg.valueMax) {
        throw std::invalid_argument(
            "TRLMap: published destination value out of routed level range");
    }
    if (append_to_run && !st.cfg.alt_width_active) {
        LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
            axiom::DiagnosticPrintf(log,
                         "[trlmap] FATAL published suffix insertion lacks width epoch\n");
        });
        std::abort();
    }

    const uint8_t bsp = st.cfg.bitSpacePower;
    const uint8_t la_bits = st.cfg.lookaheadBits;
    const uint8_t value_bits = st.cfg.valueBits;
    const uint32_t bpe = st.bitsPerEntry;
    const uint64_t route_base = st.baseSlot;
    const uint64_t local_value =
        static_cast<uint64_t>(value - st.cfg.valueMin) &
        ((value_bits >= 64) ? ~0ULL : ((1ULL << value_bits) - 1ULL));
    const uint8_t insert_width = std::min<uint8_t>(
        st.value_widths[static_cast<size_t>(value - st.cfg.valueMin)],
        la_bits);
    const detail::PackedRouteRunCopyLayout run_copy_layout(bpe);

    auto local_slot = [bsp](uint64_t hash) {
        return bsp == 0 ? uint64_t{0} : hash >> (64 - bsp);
    };
    auto chunk_for = [&](uint64_t hash) {
        return TrlSlotChunkIndex(route_base + local_slot(hash));
    };
    auto slot_for = [&](uint64_t hash) {
        return static_cast<uint32_t>(
            TrlSlotBitOffsetInChunk(route_base + local_slot(hash)));
    };
    auto is_selected = [&](size_t i) {
        return retained_actions == nullptr || retained_actions[i] == 0;
    };

    size_t stream_pos = 0;
    uint64_t inserted = 0;
    uint64_t attempted_parent = UINT64_MAX;
    while (stream_pos < n) {
        while (stream_pos < n && !is_selected(stream_pos)) ++stream_pos;
        if (stream_pos == n) break;

        if (try_fused_split) {
            // Widths are pinned and this LevelWriterGuard is already active.
            // Discover an old-parent group from the same sorted stream before
            // taking any child lock. A racing parent winner can only cause a
            // clean fallback; none of this caller's newcomers are then skipped.
            const auto& old = lay.levels[level_idx];
            const auto parent_for = [&](uint64_t hash) {
                return TrlSlotChunkIndex(old.baseSlot +
                    (hash >> (64 - old.cfg.bitSpacePower)));
            };
            const uint64_t parent = parent_for(hashes[stream_pos]);
            if (parent != attempted_parent) {
                attempted_parent = parent;
                size_t parent_end = stream_pos + 1;
                while (parent_end < n && parent_for(hashes[parent_end]) == parent)
                    ++parent_end;
                const PublishedSplitInsertion insertion{
                    hashes + stream_pos, parent_end - stream_pos,
                    value, append_to_run, lock_stats};
                if (MigrateLazyWidenParentWidthFrozen(
                        lay, level_idx, parent, true, &insertion)) {
                    inserted += parent_end - stream_pos;
                    stream_pos = parent_end;
                    continue;
                }
                // Unsupported sparse parent or another worker already owned
                // the flip. The original split and packed insertion remain
                // the fallback, with all newcomers still in this stream.
                (void)MigrateLazyWidenParentWidthFrozen(lay, level_idx, parent, true);
            }
        }

        const uint64_t chunk_idx = chunk_for(hashes[stream_pos]);
        size_t group_end = stream_pos;
        size_t group_inserts = 0;
        // Boundary discovery and newcomer counting are one pass. The caller
        // has already classified every action; repeating a whole-stream
        // validation/count pass here was measurable work in shallow folds.
        while (group_end < n && chunk_for(hashes[group_end]) == chunk_idx) {
            group_inserts += is_selected(group_end);
            ++group_end;
        }
        if (group_inserts == 0) {
            stream_pos = group_end;
            continue;
        }

        LockLevelChunkProfiled(st, chunk_idx, lock_stats);
        const auto chunk_lock_acquired = std::chrono::steady_clock::now();
        auto unlock_chunk = [&] {
            if (lock_stats != nullptr) {
                lock_stats->hold_ns += static_cast<uint64_t>(
                    std::chrono::duration_cast<std::chrono::nanoseconds>(
                        std::chrono::steady_clock::now() -
                        chunk_lock_acquired).count());
            }
            UnlockLevelChunk(st, chunk_idx);
        };
        if (!LevelChunkSegmentAttached(st, chunk_idx) &&
            EnsureLevelSegment(st, chunk_idx) == nullptr) {
            LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
                axiom::DiagnosticPrintf(log,
                             "[trlmap] FATAL cannot attach published destination "
                             "segment chunk=%llu\n",
                             static_cast<unsigned long long>(chunk_idx));
            });
            std::abort();
        }
        Chunk& chunk = LevelChunkAt(st, chunk_idx);
        const uint32_t old_count = chunk.elementCount;
        if (group_inserts > UINT32_MAX - old_count) {
            LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
                axiom::DiagnosticPrintf(log,
                             "[trlmap] FATAL published destination chunk overflow "
                             "chunk=%llu old=%u add=%zu\n",
                             static_cast<unsigned long long>(chunk_idx), old_count,
                             group_inserts);
            });
            std::abort();
        }
        const uint32_t new_count =
            old_count + static_cast<uint32_t>(group_inserts);
        const size_t new_heap = HeapAllocationSize(new_count, bpe);
        // The reader loads/pins this payload only AFTER taking this same
        // physical chunk lock. A reverse merge can therefore retain its
        // existing handle when the exact replacement class is unchanged.
        // Equality matters: accepting excess capacity would silently weaken
        // the replacement path's steady-memory bound after prior removals.
        if (!append_to_run && run_copy_layout.supported() &&
            chunk.entries_handle != 0 &&
            TrlEntriesRequestBlockSize(new_heap) == TrlChunkEntriesCapacity(chunk)) {
            uint8_t* data = PinEntries(chunk.entries_handle);
            const auto merged = detail::PrependPackedRoutesInPlace(
                data, chunk.bitmap.data(), kTrlSlotsPerChunk,
                old_count, new_count, stream_pos, group_end, run_copy_layout,
                [&](size_t i) { return slot_for(hashes[i]); },
                [&](size_t i) {
                    const uint64_t full = ExtractLookahead(
                        hashes[i], bsp, la_bits, lookaheadConsumed_);
                    const uint64_t stored = la_bits == 0
                        ? 0 : full >> (la_bits - insert_width);
                    return (stored << 1u) | (value_bits == 0 ? UINT64_C(0)
                        : local_value << (1u + la_bits));
                }, is_selected);
            if (!merged.complete || merged.inserted != group_inserts) {
                LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
                    axiom::DiagnosticPrintf(log,
                        "[trlmap] FATAL in-place published insertion conservation "
                        "chunk=%llu old=%u add=%zu inserted=%u\n",
                        static_cast<unsigned long long>(chunk_idx), old_count,
                        group_inserts, merged.inserted);
                });
                std::abort();
            }
            // Exactly the original read extent, including rounded-four
            // entry slack; no payload memset or larger retained allocation.
            const size_t used_bits = size_t{new_count} * bpe;
            const size_t used_bytes = (used_bits + 7u) / 8u;
            const size_t read_bytes = CalculateAllocationSize(new_count, bpe);
            if ((used_bits & 7u) != 0)
                data[used_bits >> 3u] &= static_cast<uint8_t>(
                    (1u << (used_bits & 7u)) - 1u);
            if (read_bytes > used_bytes)
                std::memset(data + used_bytes, 0, read_bytes - used_bytes);
            ReleaseEntries(chunk.entries_handle);
            TrlStoreElementCount(chunk, new_count);
            if (!ValidateChunkLocked(chunk, bpe, "published-inplace-post", chunk_idx, diagnostics_.context()))
                std::abort();
            if (lock_stats != nullptr) {
                lock_stats->resident_entries_read += merged.resident_entries_examined;
                lock_stats->result_entries_written +=
                    merged.resident_entries_moved + group_inserts;
                ++lock_stats->inplace_chunks;
                lock_stats->inplace_newcomers += group_inserts;
                lock_stats->inplace_allocation_bytes_avoided += new_heap;
            }
            unlock_chunk();
            inserted += group_inserts;
            stream_pos = group_end;
            continue;
        }
        if (lock_stats != nullptr) {
            lock_stats->resident_entries_read += old_count;
            lock_stats->result_entries_written += new_count;
            lock_stats->allocated_bytes += new_heap;
        }
        const uint64_t new_handle = TrlEntriesAlloc(new_heap);
        if (new_handle == 0) {
            // The old chunk is still intact. Do not fall back to the generic
            // point insert: during a mixed-width epoch it prepends a full-width
            // witness ahead of old-width residents and destroys [old][full].
            unlock_chunk();
            LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
                axiom::DiagnosticPrintf(log,
                             "[trlmap] FATAL published destination allocation "
                             "failed chunk=%llu entries=%u\n",
                             static_cast<unsigned long long>(chunk_idx), new_count);
            });
            std::abort();
        }
        uint8_t* dst = PinEntries(new_handle);
        const uint8_t* src = chunk.entries_handle == 0
            ? nullptr : PinEntries(chunk.entries_handle);
        // Ordinary prepend is a forward-only transform of disjoint storage.
        // Accumulate partial words in registers instead of repeatedly reading
        // and rewriting boundary bytes in the new Rinne-backed payload. Append
        // epochs still patch old runends and retain their existing encoder.
        const bool stream_output = !append_to_run && run_copy_layout.supported();
        detail::PackedRouteStreamWriter<> output(dst);

        uint32_t src_entry = 0;
        uint32_t dst_entry = 0;
        size_t next_new = stream_pos;
        while (next_new < group_end && !is_selected(next_new)) ++next_new;
        uint32_t next_new_slot = next_new < group_end
            ? slot_for(hashes[next_new]) : kTrlSlotsPerChunk;

        const uint64_t la_mask = la_bits == 0
            ? 0ULL
            : (la_bits >= 64 ? ~0ULL : ((1ULL << la_bits) - 1ULL));
        const uint64_t value_mask = value_bits >= 64
            ? ~0ULL : ((1ULL << value_bits) - 1ULL);
        auto emit = [&](uint64_t continuation, uint64_t lookahead,
                        uint64_t entry_value) {
            const size_t bit = static_cast<size_t>(dst_entry) * bpe;
            if (bpe <= 64) {
                const uint64_t packed =
                    (continuation & 1ULL) |
                    ((lookahead & la_mask) << 1u) |
                    (value_bits == 0 ? UINT64_C(0) :
                        (entry_value & value_mask) << (1u + la_bits));
                if (stream_output) output.Append(packed, bpe);
                else PackBits(dst, bit, packed, bpe);
            } else {
                PackBits(dst, bit, continuation, 1);
                PackBits(dst, bit + 1, lookahead, la_bits);
                PackBits(dst, bit + 1 + la_bits, entry_value, value_bits);
            }
            ++dst_entry;
        };
        auto advance_selected = [&](size_t i) {
            while (i < group_end && !is_selected(i)) ++i;
            return i;
        };

        uint64_t bitmap_word = 0;
        uint32_t bitmap_word_idx = UINT32_MAX;
        auto load_bitmap_word = [&](uint32_t slot_bit) {
            const uint32_t word = slot_bit >> 6;
            if (word != bitmap_word_idx) {
                std::memcpy(&bitmap_word, &chunk.bitmap[word * 8],
                            sizeof(bitmap_word));
                bitmap_word_idx = word;
            }
        };

        if (!append_to_run) {
            // Ordinary published insertion prepends newcomers to their runs.
            // Only newcomer slots change; all resident runs strictly between
            // two such slots are a bit-identical interval in the packed
            // stream.  The former loop still found every resident runend, but
            // then called CopyBitsAcross once PER RUN.  A bottom frontier can
            // revisit the same chunk dozens of times, turning a few changed
            // slots into thousands of tiny bit copies.  Count the intervening
            // bitmap runs, advance over exactly that many continuation bits,
            // and copy the whole unchanged interval once.  This is the same
            // stream transformation and the same atomic chunk swap; it only
            // coalesces adjacent immutable copies.
            uint32_t old_slot_cursor = 0;
            auto count_old_runs_before = [&](uint32_t end_slot) {
                uint32_t count = 0;
                uint32_t slot = old_slot_cursor;
                while (slot < end_slot) {
                    const uint32_t word_idx = slot >> 6;
                    uint64_t word = 0;
                    std::memcpy(&word, &chunk.bitmap[word_idx * 8],
                                sizeof(word));
                    const uint32_t begin_bit = slot & 63u;
                    word &= ~uint64_t{0} << begin_bit;
                    const uint32_t word_end = std::min<uint32_t>(
                        end_slot, (word_idx + 1u) << 6);
                    const uint32_t end_bit = word_end & 63u;
                    if (end_bit != 0)
                        word &= (uint64_t{1} << end_bit) - 1u;
                    count += static_cast<uint32_t>(__builtin_popcountll(word));
                    slot = word_end;
                }
                old_slot_cursor = end_slot;
                return count;
            };
            auto copy_old_runs = [&](uint32_t run_count, uint32_t slot_bit) {
                if (run_count == 0) return;
                const uint32_t run_begin = src_entry;
                uint32_t completed = 0;
                if (run_copy_layout.supported()) {
                    const auto span = detail::CopyPackedRouteRunsToStream(
                        output,
                        src, static_cast<size_t>(src_entry) * bpe,
                        old_count - src_entry, run_count, run_copy_layout);
                    src_entry += span.entries;
                    completed = span.runends;
                } else {
                    while (src_entry < old_count && completed < run_count) {
                        const size_t bit = static_cast<size_t>(src_entry) * bpe;
                        completed += static_cast<uint32_t>(
                            (src[bit >> 3] >> (bit & 7u)) & 1u);
                        ++src_entry;
                    }
                }
                if (completed != run_count) {
                    std::fprintf(
                        stderr,
                        "[trlmap] FATAL published insertion interval underrun "
                        "chunk=%llu slot=%u wanted-runs=%u found=%u old=%u\n",
                        static_cast<unsigned long long>(chunk_idx), slot_bit,
                        run_count, completed, old_count);
                    std::abort();
                }
                const uint32_t interval_count = src_entry - run_begin;
                if (!run_copy_layout.supported())
                    CopyBitsAcross(
                        dst, static_cast<size_t>(dst_entry) * bpe,
                        src, static_cast<size_t>(run_begin) * bpe,
                        static_cast<size_t>(interval_count) * bpe);
                dst_entry += interval_count;
            };

            while (next_new < group_end) {
                const uint32_t slot_bit = slot_for(hashes[next_new]);
                copy_old_runs(count_old_runs_before(slot_bit), slot_bit);

                load_bitmap_word(slot_bit);
                const bool old_occupied =
                    ((bitmap_word >> (slot_bit & 63u)) & 1ULL) != 0;

                size_t new_end = next_new;
                size_t slot_insert_count = 0;
                size_t current = next_new;
                for (;;) {
                    ++slot_insert_count;
                    const size_t following = advance_selected(current + 1);
                    if (following >= group_end) {
                        new_end = following;
                        break;
                    }
                    if (slot_for(hashes[following]) != slot_bit) {
                        new_end = following;
                        break;
                    }
                    current = following;
                }

                // Preserve Put's head insertion order: the later item is
                // emitted first.  An existing run already owns the runend;
                // otherwise the earliest newcomer (emitted last) owns it.
                size_t emitted_new = 0;
                for (size_t i = new_end; i > next_new; --i) {
                    const size_t hash_idx = i - 1;
                    if (!is_selected(hash_idx)) continue;
                    const uint64_t full_la = ExtractLookahead(
                        hashes[hash_idx], bsp, la_bits, lookaheadConsumed_);
                    const uint64_t stored_la = la_bits == 0
                        ? 0 : full_la >> (la_bits - insert_width);
                    ++emitted_new;
                    emit(!old_occupied && emitted_new == slot_insert_count
                             ? 1u : 0u,
                         stored_la, local_value);
                }
                if (emitted_new != slot_insert_count) std::abort();

                if (old_occupied) {
                    copy_old_runs(1, slot_bit);
                } else {
                    chunk.bitmap[slot_bit / 8] |=
                        static_cast<uint8_t>(1u << (slot_bit % 8));
                    if (bitmap_word_idx == (slot_bit >> 6))
                        bitmap_word |= 1ULL << (slot_bit & 63u);
                }
                old_slot_cursor = slot_bit + 1u;
                next_new = new_end;
            }

            // Everything after the final newcomer is unchanged and its exact
            // packed extent is already known.  Validation below proves that
            // its resident runends still match the untouched bitmap suffix.
            if (src_entry < old_count) {
                const uint32_t tail_count = old_count - src_entry;
                if (stream_output)
                    detail::AppendPackedRouteBits(
                        output, src, static_cast<size_t>(src_entry) * bpe,
                        static_cast<size_t>(tail_count) * bpe);
                else
                    CopyBitsAcross(
                        dst, static_cast<size_t>(dst_entry) * bpe,
                        src, static_cast<size_t>(src_entry) * bpe,
                        static_cast<size_t>(tail_count) * bpe);
                src_entry = old_count;
                dst_entry += tail_count;
            }
        } else for (uint32_t slot_bit = 0;
                    slot_bit < kTrlSlotsPerChunk; ++slot_bit) {
            while (slot_bit < next_new_slot &&
                   slot_bit < kTrlSlotsPerChunk) {
                load_bitmap_word(slot_bit);
                const uint64_t remaining =
                    bitmap_word >> (slot_bit & 63u);
                if (remaining != 0) {
                    slot_bit += static_cast<uint32_t>(
                        __builtin_ctzll(remaining));
                    break;
                }
                slot_bit = (bitmap_word_idx + 1u) << 6;
            }
            if (slot_bit > next_new_slot) slot_bit = next_new_slot;
            if (slot_bit >= kTrlSlotsPerChunk) break;

            load_bitmap_word(slot_bit);
            const bool old_occupied =
                ((bitmap_word >> (slot_bit & 63u)) & 1ULL) != 0;
            const bool has_new =
                next_new < group_end && next_new_slot == slot_bit;
            if (!old_occupied && !has_new) continue;

            size_t new_end = next_new;
            size_t slot_insert_count = 0;
            if (has_new) {
                size_t current = next_new;
                for (;;) {
                    ++slot_insert_count;
                    const size_t following = advance_selected(current + 1);
                    if (following >= group_end) {
                        new_end = following;
                        next_new_slot = kTrlSlotsPerChunk;
                        break;
                    }
                    const uint32_t following_slot = slot_for(hashes[following]);
                    if (following_slot != slot_bit) {
                        new_end = following;
                        next_new_slot = following_slot;
                        break;
                    }
                    current = following;
                }
            }

            if (append_to_run && has_new) {
                if (old_occupied) {
                    const uint32_t run_begin = src_entry;
                    bool run_done = false;
                    while (src_entry < old_count) {
                        const size_t bit =
                            static_cast<size_t>(src_entry) * bpe;
                        const uint64_t continuation =
                            UnpackBits(src, bit, 1);
                        ++src_entry;
                        if (continuation == 1) {
                            run_done = true;
                            break;
                        }
                    }
                    if (!run_done) {
                        LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
                            axiom::DiagnosticPrintf(log,
                                         "[trlmap] FATAL published append old-stream "
                                         "underrun chunk=%llu slot=%u old=%u\n",
                                         static_cast<unsigned long long>(chunk_idx),
                                         slot_bit, old_count);
                        });
                        std::abort();
                    }
                    const uint32_t run_count = src_entry - run_begin;
                    CopyBitsAcross(
                        dst, static_cast<size_t>(dst_entry) * bpe,
                        src, static_cast<size_t>(run_begin) * bpe,
                        static_cast<size_t>(run_count) * bpe);
                    PackBits(dst,
                             static_cast<size_t>(dst_entry + run_count - 1) * bpe,
                             0, 1);
                    dst_entry += run_count;
                } else {
                    chunk.bitmap[slot_bit / 8] |=
                        static_cast<uint8_t>(1u << (slot_bit % 8));
                    if (bitmap_word_idx == (slot_bit >> 6))
                        bitmap_word |= 1ULL << (slot_bit & 63u);
                }

                size_t emitted_new = 0;
                for (size_t i = next_new; i < new_end; ++i) {
                    if (!is_selected(i)) continue;
                    const uint64_t full_la = ExtractLookahead(
                        hashes[i], bsp, la_bits, lookaheadConsumed_);
                    const uint64_t stored_la = la_bits == 0
                        ? 0 : full_la >> (la_bits - insert_width);
                    ++emitted_new;
                    emit(emitted_new == slot_insert_count ? 1u : 0u,
                         stored_la, local_value);
                }
                next_new = new_end;
                continue;
            }

            if (has_new) {
                for (size_t i = new_end; i > next_new; --i) {
                    const size_t hash_idx = i - 1;
                    if (!is_selected(hash_idx)) continue;
                    const uint64_t full_la = ExtractLookahead(
                        hashes[hash_idx], bsp, la_bits, lookaheadConsumed_);
                    const uint64_t stored_la = la_bits == 0
                        ? 0 : full_la >> (la_bits - insert_width);
                    emit(!old_occupied && hash_idx == next_new ? 1u : 0u,
                         stored_la, local_value);
                }
                next_new = new_end;
                if (!old_occupied) {
                    chunk.bitmap[slot_bit / 8] |=
                        static_cast<uint8_t>(1u << (slot_bit % 8));
                    if (bitmap_word_idx == (slot_bit >> 6))
                        bitmap_word |= 1ULL << (slot_bit & 63u);
                }
            }

            if (old_occupied) {
                const uint32_t run_begin = src_entry;
                bool run_done = false;
                while (src_entry < old_count) {
                    const size_t bit = static_cast<size_t>(src_entry) * bpe;
                    const uint64_t continuation = UnpackBits(src, bit, 1);
                    ++src_entry;
                    if (continuation == 1) {
                        run_done = true;
                        break;
                    }
                }
                if (!run_done) {
                    LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
                        axiom::DiagnosticPrintf(log,
                                     "[trlmap] FATAL published insertion old-stream "
                                     "underrun chunk=%llu slot=%u old=%u\n",
                                     static_cast<unsigned long long>(chunk_idx),
                                     slot_bit, old_count);
                    });
                    std::abort();
                }
                const uint32_t run_count = src_entry - run_begin;
                CopyBitsAcross(
                    dst, static_cast<size_t>(dst_entry) * bpe,
                    src, static_cast<size_t>(run_begin) * bpe,
                    static_cast<size_t>(run_count) * bpe);
                dst_entry += run_count;
            }
        }

        if (stream_output) {
            output.Finish();
            if (lock_stats != nullptr) ++lock_stats->stream_chunks;
        }
        {
            const size_t used_bits = static_cast<size_t>(dst_entry) * bpe;
            const size_t read_bytes =
                CalculateAllocationSize(dst_entry, bpe);
            const size_t used_bytes = (used_bits + 7) / 8;
            if (!stream_output && (used_bits & 7) != 0) {
                dst[used_bits >> 3] &= static_cast<uint8_t>(
                    (1u << (used_bits & 7)) - 1u);
            }
            if (read_bytes > used_bytes)
                std::memset(dst + used_bytes, 0, read_bytes - used_bytes);
        }

        if (src != nullptr) ReleaseEntries(chunk.entries_handle);
        ReleaseEntries(new_handle);
        if (src_entry != old_count || dst_entry != new_count ||
            next_new != group_end) {
            LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
                axiom::DiagnosticPrintf(log,
                             "[trlmap] FATAL published insertion conservation "
                             "chunk=%llu old=%u read=%u add=%zu emitted=%u "
                             "stream=%zu/%zu\n",
                             static_cast<unsigned long long>(chunk_idx), old_count,
                             src_entry, group_inserts, dst_entry, next_new,
                             group_end);
            });
            std::abort();
        }
        const uint64_t old_handle = chunk.entries_handle;
        TrlStoreEntriesHandle(chunk, new_handle);
        TrlChunkSetEntriesCapacity(chunk, new_heap);
        TrlStoreElementCount(chunk, dst_entry);
        if (old_handle != 0) TrlEntriesFree(old_handle);
        if (!ValidateChunkLocked(chunk, bpe, "published-insert-post",
                                 chunk_idx, diagnostics_.context())) {
            std::abort();
        }
        unlock_chunk();

        inserted += group_inserts;
        stream_pos = group_end;
    }

    if (inserted != insert_count) {
        LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
            axiom::DiagnosticPrintf(log,
                         "[trlmap] FATAL published insertion total mismatch "
                         "inserted=%llu expected=%zu\n",
                         static_cast<unsigned long long>(inserted), insert_count);
        });
        std::abort();
    }
    if (level_packed_entry_counts_ && level_idx < level_packed_entry_counts_len_)
        level_packed_entry_counts_[level_idx].fetch_add(
            inserted, std::memory_order_relaxed);
}

// Remove up to to_remove[v] entries matching (hash, v) from `hash`'s slot run
// in `level_idx`. Used by cross-level Compact after the replacement entry has
// been inserted in the new value's level. Caller holds no chunk locks.
void TRLMap::RemoveMatchingFromLevel(const Layout& lay, uint32_t level_idx,
                                     uint64_t hash,
                                     std::unordered_map<uint16_t, int>& to_remove) {
    // Redirect-aware (compaction/migration interleaving): each chunk is
    // authoritative on exactly one side — old until its valid bit flips under
    // its lock, staging after. Within the caller's single RCU read section at
    // most one migration transition is visible (the next migration cannot
    // start until this section ends), so the staging side needs no recheck.
    // Matching predicates are side-specific: the staging LevelState carries
    // the staging cfg (bsp/la/value widths), so lookahead extraction and
    // width-clamped comparison are automatically in staging terms.
    const MigrationState* mig = MigrationForLevel(lay, level_idx);
    if (mig == nullptr) {
        const LevelState& only = lay.levels[level_idx];
        (void)RemoveMatchingFromLevelSide(only, only.storage->chunk_segs,
                                          only.storage->lock_bitmap, level_idx, hash,
                                          to_remove, nullptr);
        return;
    }
    const LevelState& st = lay.levels[level_idx];
    const uint64_t local =
        (st.cfg.bitSpacePower == 0) ? 0 : (hash >> (64 - st.cfg.bitSpacePower));
    const uint64_t chunkIdx = TrlSlotChunkIndex(st.baseSlot + local);
    const bool flipped = MigrationTracks(lay, mig, chunkIdx) &&
                         MigrationAuthority(lay, mig, chunkIdx) == 0;
    if (!flipped) {
        if (RemoveMatchingFromLevelSide(st, st.storage->chunk_segs,
                                        st.storage->lock_bitmap,
                                        level_idx, hash, to_remove, mig)) {
            return;  // handled on the live side (authoritative under its lock)
        }
        // flipped between routing and locking: fall through to staging
    }
    const LevelState& staging = mig->staging_levels[level_idx];
    (void)RemoveMatchingFromLevelSide(staging, staging.storage->chunk_segs,
                                      staging.storage->lock_bitmap, level_idx, hash,
                                      to_remove, nullptr);
}

bool TRLMap::RemoveMatchingFromLevelSide(const LevelState& st, Chunk** chunk_segs,
                                         std::atomic<uint8_t>* lock_table,
                                         uint32_t level_idx, uint64_t hash,
                                         std::unordered_map<uint16_t, int>& to_remove,
                                         const MigrationState* recheck_mig) {
    const uint8_t bsp = st.cfg.bitSpacePower;
    const uint8_t laBits = st.cfg.lookaheadBits;
    const uint8_t vBits = st.cfg.valueBits;
    const uint32_t bpe = st.bitsPerEntry;
    const size_t maskVectorSize = st.continuationBitMask.size();
    const uint64_t lookahead = ExtractLookahead(hash, bsp, laBits, lookaheadConsumed_);
    const uint64_t local = (bsp == 0) ? 0 : (hash >> (64 - bsp));
    const uint64_t slot = st.baseSlot + local;
    const uint64_t bitOffset = TrlSlotBitOffsetInChunk(slot);
    const uint64_t chunkIdx = TrlSlotChunkIndex(slot);
    const uint64_t physicalChunkIdx = chunkIdx - st.baseChunk;

    ChunkReadLock chunk_lock;
    chunk_lock.Lock(lock_table, physicalChunkIdx);
    // Live-side authority recheck: the migration loop flips old_chunk_valid
    // under this same lock, so holding it and seeing valid==1 makes this chunk
    // authoritative for the whole operation. If it flipped before we locked,
    // the entries now live in staging — the caller retries there.
    if (MigrationTracks(st, recheck_mig, chunkIdx) &&
        MigrationAuthority(st, recheck_mig, chunkIdx) == 0) {
        return false;
    }
    // Retain the one RCU-protected load.  Re-reading through SegAt() after a
    // non-null check would allow segment reclamation to detach the table slot
    // between the two loads, even though this old allocation itself remains
    // alive until the grace period ends.
    Chunk* chunk_ptr = LoadChunkAt(chunk_segs, physicalChunkIdx);
    if (chunk_ptr == nullptr) {
        return true;   // released slot: nothing to remove
    }
    Chunk& chunk = *chunk_ptr;
    const size_t bmByte = static_cast<size_t>(bitOffset / 8);
    const size_t bmBit = bitOffset % 8;
    if ((chunk.bitmap[bmByte] & (1u << bmBit)) == 0) {
        return true;
    }
    const auto fail_invariant = [&](const char* site) {
        DiagnosticScope diagnostic_scope(diagnostics_.context());
        FailInvariant(site, io_retry_owner_);
    };
    std::optional<EntriesPin> entries(std::in_place, chunk.entries_handle);
    uint8_t* targetArray = entries->ptr;
    const uint32_t elementCount = chunk.elementCount;
    if (!targetArray || elementCount == 0)
        fail_invariant("trl-remove-occupied-slot-without-entries");
    if (bpe == 0 || maskVectorSize == 0 ||
        (static_cast<size_t>(elementCount) * bpe + 7) / 8 > TrlChunkEntriesCapacity(chunk))
        fail_invariant("trl-remove-invalid-packed-extent");
    if (!ValidateChunkLocked(chunk, bpe, "remove-pre", chunkIdx, diagnostics_.context()))
        fail_invariant("trl-remove-pre-validation");

    // Locate the run for this slot (same fast-scan as Get/Compact).
    int slotCount = 0;
    {
        const uint64_t endByte = bitOffset / 8;
        const uint64_t endBitPos = bitOffset % 8;
        for (uint64_t i = 0; i < endByte; i++)
            slotCount += PopCount8(chunk.bitmap[static_cast<size_t>(i)]);
        const uint8_t lastByte = chunk.bitmap[static_cast<size_t>(endByte)];
        const uint8_t lastByteStripped = (endBitPos == 0) ? 0 : (lastByte & ((1 << endBitPos) - 1));
        slotCount += PopCount8(lastByteStripped);
    }
    uint32_t runStart = 0;
    if (slotCount > 0) {
        uint32_t slotsCovered = 0;
        size_t totalBits = static_cast<size_t>(elementCount) * bpe;
        size_t numUint64Chunks = (totalBits + 63) / 64;
        uint32_t fastScanEntryIdx = 0;
        for (size_t fastChunkIdx = 0; fastChunkIdx < numUint64Chunks && slotsCovered < static_cast<uint32_t>(slotCount); fastChunkIdx++) {
            uint64_t dataWord = 0;
            size_t byteOffset = (fastChunkIdx * 64) / 8;
            size_t arraySizeBytes = CalculateAllocationSize(elementCount, bpe);
            size_t bytesToRead = 8;
            if (byteOffset + bytesToRead > arraySizeBytes) bytesToRead = arraySizeBytes - byteOffset;
            for (size_t j = 0; j < bytesToRead && (byteOffset + j) < arraySizeBytes; j++) {
                dataWord |= (static_cast<uint64_t>(targetArray[byteOffset + j]) << (j * 8));
            }
            size_t maskIdx = fastChunkIdx % maskVectorSize;
            uint64_t mask = st.continuationBitMask[maskIdx];
            slotsCovered += static_cast<uint32_t>(__builtin_popcountll(dataWord & mask));
            fastScanEntryIdx = static_cast<uint32_t>((fastChunkIdx + 1) * 64 / bpe);
            if (fastScanEntryIdx > elementCount) fastScanEntryIdx = elementCount;
        }
        uint32_t startBacktrack = (fastScanEntryIdx > (64 / bpe)) ? (fastScanEntryIdx - static_cast<uint32_t>(64 / bpe)) : 0;
        if (startBacktrack > elementCount) startBacktrack = elementCount;
        slotsCovered = 0;
        for (uint32_t i = 0; i < startBacktrack; i++) {
            size_t ebo = i * bpe;
            if (((targetArray[ebo / 8] >> (ebo % 8)) & 1) == 1) slotsCovered++;
        }
        for (uint32_t i = startBacktrack; i < elementCount; i++) {
            size_t ebo = i * bpe;
            uint8_t entryContinuation = (targetArray[ebo / 8] >> (ebo % 8)) & 1;
            if (entryContinuation == 1) {
                slotsCovered++;
                if (slotsCovered >= static_cast<uint32_t>(slotCount)) {
                    runStart = i + 1;
                    break;
                }
            }
            runStart = i + 1;
        }
    }
    if (runStart >= elementCount)
        fail_invariant("trl-remove-missing-packed-run");
    uint32_t runEnd = runStart;
    bool terminated = false;
    for (uint32_t j = runStart; j < elementCount; j++) {
        size_t ebo = j * bpe;
        uint8_t jContinuation = (targetArray[ebo / 8] >> (ebo % 8)) & 1;
        runEnd = j + 1;
        if (jContinuation == 1) { terminated = true; break; }
    }

    if (!terminated) fail_invariant("trl-remove-unterminated-packed-run");

    // Every allocation completes before packed mutation. Restore only this
    // run's tentative request consumption if selection or scratch refuses;
    // previously completed chunks retain their exact removal/count boundary.
    std::vector<uint32_t> indices;
    std::unordered_set<uint32_t> remove_set;
    std::vector<uint8_t> temp;
    uint32_t K = 0, keptCount = 0;
    const auto restore_requests = [&]() noexcept {
        for (uint32_t j : indices) {
            const uint64_t local_value = UnpackBits(targetArray,
                static_cast<size_t>(j) * bpe + 1 + laBits, vBits);
            auto found = to_remove.find(static_cast<uint16_t>(st.cfg.valueMin + local_value));
            ++found->second; // exactly the existing entry decremented below
        }
    };
    try {
        // Collect matches at each candidate's own valid width.
        for (uint32_t j = runStart; j < runEnd; j++) {
            size_t lbo = j * bpe + 1;
            uint64_t entryLookahead = UnpackBits(targetArray, lbo, laBits);
            uint64_t entryValueLocal = UnpackBits(targetArray, lbo + laBits, vBits);
            if (entryValueLocal >= st.value_widths.size() ||
                static_cast<uint64_t>(st.cfg.valueMin) + entryValueLocal > st.cfg.valueMax)
                fail_invariant("trl-remove-value-out-of-range");
            const uint8_t w = st.value_widths[static_cast<size_t>(entryValueLocal)];
            if (!LaMatches(entryLookahead, lookahead, laBits, w, st.cfg.alt_width,
                           st.cfg.alt_width_active)) continue;
            const uint16_t v = static_cast<uint16_t>(st.cfg.valueMin + entryValueLocal);
            auto it = to_remove.find(v);
            if (it != to_remove.end() && it->second > 0) {
                indices.push_back(j);
                it->second--;
            }
        }
        K = static_cast<uint32_t>(indices.size());
        if (K == 0) {
            return true;
        }
        keptCount = (runEnd - runStart) - K;
        remove_set.insert(indices.begin(), indices.end());

        // Repack kept run entries (order preserved).
        const size_t tempBytes = (static_cast<size_t>(keptCount) * bpe + 7) / 8;
        temp.resize(tempBytes);
    } catch (const std::bad_alloc&) {
        restore_requests();
        DiagnosticScope diagnostic_scope(diagnostics_.context());
        FailIoTerminal(ENOMEM, "trl-remove-preparation-allocation", io_retry_owner_);
    } catch (const IoShutdownError&) {
        restore_requests();
        throw;
    }
    size_t tempBitOff = 0;
    for (uint32_t j = runStart; j < runEnd; j++) {
        if (remove_set.count(j)) continue;
        CopyBitsAcross(temp.data(), tempBitOff, targetArray,
                       static_cast<size_t>(j) * bpe, bpe);
        tempBitOff += bpe;
    }
    for (uint32_t i = 0; i < keptCount; i++) {
        CopyBitsAcross(targetArray, (static_cast<size_t>(runStart) + i) * bpe,
                       temp.data(), static_cast<size_t>(i) * bpe, bpe);
    }

    if (keptCount > 0) {
        // The surviving last entry is the slot boundary.
        const size_t lastKeptBit = (static_cast<size_t>(runStart) + keptCount - 1) * bpe;
        targetArray[lastKeptBit / 8] |= static_cast<uint8_t>(1u << (lastKeptBit % 8));
    } else {
        // Run emptied: clear the slot's bitmap bit.
        chunk.bitmap[bmByte] &= static_cast<uint8_t>(~(1u << bmBit));
    }

    // Shift the tail left by K entries.
    const size_t tailBits = (static_cast<size_t>(elementCount) - runEnd) * bpe;
    if (tailBits > 0) {
        ShiftBitsLeft(targetArray,
                      static_cast<size_t>(runEnd) * bpe,
                      (static_cast<size_t>(runStart) + keptCount) * bpe,
                      tailBits);
    }
    TrlStoreElementCount(chunk, elementCount - K);

    if (level_packed_entry_counts_ && level_idx < level_packed_entry_counts_len_) {
        level_packed_entry_counts_[level_idx].fetch_sub(K, std::memory_order_relaxed);
    }

    entries.reset();
    MaybeShrinkChunkEntries(chunk, bpe);
    if (!ValidateChunkLocked(chunk, bpe, "remove-post", chunkIdx, diagnostics_.context())) {
        LogDiagnostic(axiom::LogLevel::Info, "routing", [&](std::ostream& log) {
            axiom::DiagnosticPrintf(log,
                         "[trl-validate] remove forensics: slot %llu runStart %u runEnd %u K %u "
                         "keptCount %u elementCount(before) %u slotCount %d bpe %u\n",
                         static_cast<unsigned long long>(slot), runStart, runEnd, K, keptCount,
                         elementCount, slotCount, bpe);
        });
        // Localize the skew: segment boundary counts (entries) vs bitmap populations.
        {
            EntriesPin forensic_entries(chunk.entries_handle);
            const uint8_t* arr = forensic_entries.ptr;
            const uint32_t n = chunk.elementCount;
            const uint32_t runNewEnd = runStart + keptCount;
            uint32_t contBefore = 0, contRun = 0, contAfter = 0;
            for (uint32_t j = 0; j < n; j++) {
                size_t ebo = static_cast<size_t>(j) * bpe;
                uint8_t c = (arr[ebo / 8] >> (ebo % 8)) & 1u;
                if (j < runStart) contBefore += c;
                else if (j < runNewEnd) contRun += c;
                else contAfter += c;
            }
            uint32_t bmBefore = 0, bmSelf = 0, bmAfter = 0;
            for (uint64_t b = 0; b < kTrlSlotsPerChunk; b++) {
                uint8_t bit = (chunk.bitmap[b / 8] >> (b % 8)) & 1u;
                if (b < bitOffset) bmBefore += bit;
                else if (b == bitOffset) bmSelf = bit;
                else bmAfter += bit;
            }
            LogDiagnostic(axiom::LogLevel::Info, "routing", [&](std::ostream& log) {
                axiom::DiagnosticPrintf(log,
                             "[trl-validate] segments: contBefore %u (bmBefore %u), contRun %u (bmSelf %u), "
                             "contAfter %u (bmAfter %u)\n",
                             contBefore, bmBefore, contRun, bmSelf, contAfter, bmAfter);
            });
        }
        fail_invariant("trl-remove-post-validation");
    }
    return true;
}

uint64_t TRLMap::HashOfKey(const uint8_t* key, size_t keyLen) const {
    return HashKey(key, keyLen);
}

uint8_t TRLMap::GetValueWidth(uint16_t value) const {
    RcuReadGuard rcu;
    const Layout& lay = *rcu_dereference(layout_);
    const uint32_t li = LevelForValue(lay.levels, value);
    const LevelState& st =
        MigrationForLevel(lay, li) != nullptr && MigrationForLevel(lay, li)->lazy_regeneration_widen &&
                MigrationForLevel(lay, li)->modified_level == li
            ? MigrationForLevel(lay, li)->staging_levels[li] : lay.levels[li];
    if (value < st.cfg.valueMin || value > st.cfg.valueMax) return 255;
    const size_t local = static_cast<size_t>(value - st.cfg.valueMin);
    if (local >= st.value_widths.size()) return 255;
    return st.value_widths[local];
}

std::string TRLMap::DrainDiagString() const {
    RcuReadGuard rcu;
    const Layout& lay = *rcu_dereference(layout_);
    std::ostringstream os;
    double fc_total = 0.0;
    double fc_now_total = 0.0;
    int field_k_drift_levels = 0;
    int field_k_pending_levels = 0;
    int field_k_pending_bits = 0;
    int field_k_pending_max_bits = 0;
    int field_k_headroom_levels = 0;
    int global_k = 0;
    if (level_load_governor_fpr_ > 0.0) {
        const uint64_t distinct_estimate = GetDistinctHashEstimate();
        const uint64_t query_population = static_cast<uint64_t>(std::ceil(
            static_cast<double>(distinct_estimate) * 1.03));
        global_k = ComputeGlobalContractK(query_population,
                                          level_load_governor_fpr_);
    }
    for (size_t li = 0; li < lay.levels.size(); ++li) {
        const LevelState& st = lay.levels[li];
        const uint64_t slots = 1ULL << st.cfg.bitSpacePower;
        const uint64_t n = GetLevelPackedEntryCount(li);
        uint32_t w0 = 0;
        uint8_t wmin = 255, wmax = 0;
        for (uint8_t w : st.value_widths) {
            if (w == 0) ++w0;
            if (w < wmin) wmin = w;
            if (w > wmax) wmax = w;
        }
        if (st.value_widths.empty()) wmin = 0;
        // la/target/stable are here because "governor=pending" alone is undiagnosable:
        // a drain can ride its 600s cap with compaction quiescent and no way to tell
        // whether the governor is waiting on a target it cannot reach, oscillating so
        // governor_stable_ never reaches kGovernorStable, or simply mid-episode.
        // target_key is bsp_eff*1000 + la_t as stored by the debounce.
        const int tk = (li < governor_prev_target_.size()) ? governor_prev_target_[li] : -1;
        const int stbl = (li < governor_stable_.size()) ? governor_stable_[li] : -1;
        // EXPECTED FALSE CANDIDATES PER QUERY, from the widths entries ACTUALLY
        // carry rather than from the field width. This closes the loop that was
        // open all along: K_target is computed from cfg.lookaheadBits (the FIELD),
        // while discrimination is set by value_widths (the REGISTRY), and widening
        // drains the registry without touching the field. So the governor can
        // report a 5.5% FPR while the read path pays 33% -- a value at width 0
        // has NO fingerprint beyond the slot index, and its rate is n/2^bsp.
        //   fc   = sum over values of n_v / 2^(bsp + w_v), uniform n_v = n/V
        //   keff = log2(n / fc), i.e. the K that would produce the same rate,
        //          directly comparable to tgt above. keff << tgt means drained.
        // fc is computed at the FIELD width, i.e. what this level costs a query
        // once regeneration has restored entries to cfg.lookaheadBits. It is NOT
        // averaged over value_widths: a level's value range is K_t ids (s0 = k_l0,
        // s = k_general) and not all of them hold a live run at any instant, so idle
        // values hold nothing. Spreading n over all of them
        // attributes a fifth of the level's entries to each width-0 idle value and
        // overstates fc ~4x (measured 1.25 predicted vs 0.31-0.40 actual). w0/wmin
        // above still show drain state; they just cannot be turned into a rate
        // without per-value entry counts, which the map does not track.
        const double fc =
            n ? static_cast<double>(n) /
                    std::pow(2.0, static_cast<double>(st.cfg.bitSpacePower) +
                                      static_cast<double>(st.cfg.lookaheadBits))
              : 0.0;
        fc_total += fc;
        const double keff = (fc > 0.0 && n) ? std::log2(static_cast<double>(n) / fc) : 0.0;
        if (n && global_k > 0) {
            const int field_k = static_cast<int>(
                st.cfg.bitSpacePower + st.cfg.lookaheadBits);
            if (field_k < global_k) {
                const int regeneration_floor = static_cast<int>(
                    regeneration_keff_floor_.load(std::memory_order_relaxed));
                const bool stable_bottom =
                    st.cfg.valueBits == 0 && st.cfg.valueMin == st.cfg.valueMax;
                // A stable bottom is regenerated only by its next fold.  Its
                // population and witnessed field remain fixed between folds,
                // while upper levels can advance global K by more than one
                // integral epoch before the next causal boundary.  The next
                // fold can replenish the complete gap from full hashes (the
                // 2B run exercised K32 -> K34 in one epoch), so the invariant
                // is that the field has not fallen below its last witnessed
                // regeneration floor -- not that global growth stopped after
                // one bit.  Keep the entire gap visible as pending debt.
                const int pending_bits = global_k - field_k;
                if (stable_bottom && regeneration_floor > 0 &&
                    field_k >= regeneration_floor) {
                    ++field_k_pending_levels;
                    field_k_pending_bits += pending_bits;
                    field_k_pending_max_bits =
                        std::max(field_k_pending_max_bits, pending_bits);
                } else {
                    ++field_k_drift_levels;
                }
            }
            if (field_k > global_k) ++field_k_headroom_levels;
        }
        // FC_NOW: the SAME rate computed from the widths entries ACTUALLY carry,
        // weighted by per-value live entry counts -- the number the field-width
        // fc above cannot be (its own comment says so: it needs per-value entry
        // counts, which the map did not track until value_entries_). fcN/kN are
        // the CURRENT expected false-candidate rate and effective K; fc/keff
        // above are the post-regeneration bound. log2(fcN/fc) is this level's
        // regeneration debt in bits. nv is the counter's own view of n -- a
        // persistent nv-vs-n gap means an insert/remove path is not hooked.
        double fc_now = 0.0;
        uint64_t nv_sum = 0;
        for (size_t vi = 0; vi < st.value_widths.size(); ++vi) {
            const size_t vid = static_cast<size_t>(st.cfg.valueMin) + vi;
            const uint64_t nv = (vid < kTrlMaxValueId)
                ? value_entries_[vid].load(std::memory_order_relaxed) : 0;
            if (!nv) continue;
            nv_sum += nv;
            fc_now += static_cast<double>(nv) /
                      std::pow(2.0, static_cast<double>(st.cfg.bitSpacePower) +
                                        static_cast<double>(st.value_widths[vi]));
        }
        fc_now_total += fc_now;
        const double keff_now =
            (fc_now > 0.0 && nv_sum) ? std::log2(static_cast<double>(nv_sum) / fc_now) : 0.0;
        const uint64_t rgn = (li < replenish_count_.size())
            ? replenish_count_[li].load(std::memory_order_relaxed) : 0;
        os << (li ? " " : "") << "L" << li << " bsp" << int(st.cfg.bitSpacePower)
           << " la" << int(st.cfg.lookaheadBits)
           << " fill=" << std::fixed << std::setprecision(2)
           << (slots ? static_cast<double>(n) / static_cast<double>(slots) : 0.0)
           << " w0=" << w0 << " wmin=" << int(wmin) << " wmax=" << int(wmax)
           << " tgt=" << (tk >= 0 ? tk / 1000 : -1) << "/" << (tk >= 0 ? tk % 1000 : -1)
           << " stable=" << stbl
           << " n=" << n
           << " fc=" << std::setprecision(3) << fc
           << " keff=" << std::setprecision(1) << keff
           << " nv=" << nv_sum
           << " fcN=" << std::setprecision(3) << fc_now
           << " kN=" << std::setprecision(1) << keff_now
           << " rgn=" << rgn;
    }
    // Predicted wasted probes per Get, to compare directly against the harness's
    // measured wasted-probes/get. Agreement means the model explains the read amp;
    // disagreement means there is a second source of wasted probes.
    // FC_TOTAL is the post-regeneration bound (field width); FC_NOW is what the
    // current widths + entry weights predict a Get pays TODAY. Measured
    // wasted-probes fp= should track FC_NOW; the FC_NOW/FC_TOTAL ratio, in
    // log2, is the whole tree's regeneration debt in bits.
    os << " | U_HASHES=" << GetDistinctHashEstimate()
       << " K_GLOBAL=" << global_k
       << " K_FIELD_DRIFT_LEVELS=" << field_k_drift_levels
       << " K_FIELD_PENDING_LEVELS=" << field_k_pending_levels
       << " K_FIELD_PENDING_BITS=" << field_k_pending_bits
       << " K_FIELD_PENDING_MAX_BITS=" << field_k_pending_max_bits
       << " K_FIELD_HEADROOM_LEVELS=" << field_k_headroom_levels
       << " K_REGEN_FLOOR="
       << regeneration_keff_floor_.load(std::memory_order_relaxed)
       << " FC_TOTAL=" << std::setprecision(3) << fc_total
       << " FC_NOW=" << std::setprecision(3) << fc_now_total
       << " GOV_RELA_DEFER="
       << governor_rela_deferrals_.load(std::memory_order_relaxed)
       << " GOV_TRANSITION_DEFER="
       << governor_transition_deferrals_.load(std::memory_order_relaxed);
    return os.str();
}

void TRLMap::Compact(const uint8_t* key, size_t keyLen, uint16_t new_value,
                    const std::vector<uint16_t>& old_values,
                    const std::string& sstable_id) {
    // Interleaves with migrations (previously: spin-wait for a migration-free
    // snapshot, which serialized compaction behind every governor episode and
    // vice versa — Compact stalling on mig was the root of the drain
    // serialization and, historically, the thrash-starvation loop). Authority
    // is per-chunk: CompactWithLayout rechecks old_chunk_valid under each
    // chunk lock and decomposes onto redirect-aware paths when flipped. The
    // safety envelope (author-approved): the new route is inserted BEFORE old
    // routes are removed, so every transient state is a route SUPERSET —
    // extra candidates reject on probe or resolve to the same relocated
    // value; a transient absence (the dangerous direction) cannot occur.
    RcuReadGuard rcu;
    const Layout& lay = *rcu_dereference(layout_);
    CompactWithLayout(lay, key, keyLen, new_value, old_values, sstable_id);
}

void TRLMap::CompactHash(uint64_t hash, uint16_t new_value,
                         const std::vector<uint16_t>& old_values) {
    // Deferred route flip (called from the post-registration sweep): same
    // interleaving-safe core as Compact, no segment append (the output's .trl
    // was written during the merge).
    RcuReadGuard rcu;
    const Layout& lay = *rcu_dereference(layout_);
    CompactHashWithLayout(lay, hash, new_value, old_values, std::string());
}

void TRLMap::AppendHashToSegment(uint64_t hash, const std::string& sstable_id) {
    RcuReadGuard rcu;
    const Layout& lay = *rcu_dereference(layout_);
    AppendToSstableSegment(lay, hash, sstable_id);
}

void TRLMap::PurgeDeltaValues(const std::vector<uint16_t>& values) {
    // Value-only delta purge (arch v2 4e): the reset path has no hash list,
    // so scan every shard. The delta is small by construction (capped; the
    // default cap is 0 = empty), so the full scan is cheap and rare.
    if (delta_cap_ == 0 || values.empty()) return;
    for (auto& sh : delta_) {
        std::lock_guard<std::mutex> lk(sh.mu);
        for (auto it = sh.map.begin(); it != sh.map.end();) {
            auto& vals = it->second;
            const size_t before = vals.size();
            vals.erase(std::remove_if(vals.begin(), vals.end(),
                                      [&](uint16_t v) {
                                          return std::find(values.begin(), values.end(), v) !=
                                                 values.end();
                                      }),
                       vals.end());
            if (vals.size() != before)
                delta_entries_.fetch_sub(before - vals.size(), std::memory_order_relaxed);
            if (vals.empty()) it = sh.map.erase(it);
            else ++it;
        }
    }
}

void TRLMap::DeltaRemoveValues(const uint64_t* hashes, size_t n,
                               const std::vector<uint16_t>& values) {
    // A route-flip sweep retires input buckets; any of their routes still sitting
    // in the delta must go too, or a folded delta would resurrect a route to a
    // bucket whose files were unlinked -> read of a deleted run.
    if (delta_cap_ == 0 || n == 0 || values.empty()) return;
    for (size_t i = 0; i < n; ++i) {
        DeltaShard& sh = delta_[DeltaShardFor(hashes[i])];
        std::lock_guard<std::mutex> lk(sh.mu);
        auto it = sh.map.find(hashes[i]);
        if (it == sh.map.end()) continue;
        auto& vals = it->second;
        const size_t before = vals.size();
        vals.erase(std::remove_if(vals.begin(), vals.end(),
                                  [&](uint16_t v) {
                                      return std::find(values.begin(), values.end(), v) !=
                                             values.end();
                                  }),
                   vals.end());
        if (vals.size() != before)
            delta_entries_.fetch_sub(before - vals.size(), std::memory_order_relaxed);
        if (vals.empty()) sh.map.erase(it);
    }
}

void TRLMap::RemoveMatchingBatchFromLevel(const Layout& lay, uint32_t level_idx,
                                          const std::vector<uint16_t>& values,
                                          RemoveBatchItems& items,
                                          bool exact_shrink,
                                          bool refresh_full_width,
                                          size_t range_begin,
                                          size_t range_end,
                                          bool presorted,
                                          const LevelState* forced_side) {
    if (items.empty()) return;
    range_end = std::min(range_end, items.size());
    if (range_begin >= range_end) return;
    const LevelState& st = forced_side != nullptr
        ? *forced_side : lay.levels[level_idx];
    const uint8_t laBits = st.cfg.lookaheadBits;
    const uint8_t vBits = st.cfg.valueBits;
    const uint32_t bpe = st.bitsPerEntry;
    const MigrationState* mig = forced_side == nullptr ? MigrationForLevel(lay, level_idx) : nullptr;
    const auto fail_invariant = [&](const char* site) {
        DiagnosticScope diagnostics(diagnostics_.context());
        FailInvariant(site, io_retry_owner_);
    };
    const auto item_slot = [&](const RemoveBatchItem& item) {
        const uint64_t local = st.cfg.bitSpacePower == 0
            ? 0 : (item.hash >> (64 - st.cfg.bitSpacePower));
        return st.baseSlot + local;
    };
    const auto item_chunk = [&](const RemoveBatchItem& item) {
        return TrlSlotChunkIndex(item_slot(item));
    };
    const auto item_bit_off = [&](const RemoveBatchItem& item) {
        return static_cast<uint32_t>(
            TrlSlotBitOffsetInChunk(item_slot(item)));
    };
    const auto item_lookahead = [&](const RemoveBatchItem& item) {
        return ExtractLookahead(item.hash, st.cfg.bitSpacePower,
                                st.cfg.lookaheadBits, lookaheadConsumed_);
    };
    // Each request tracks which source values it has already matched. This is
    // deliberately a fixed word, supporting fanouts through 64. The former
    // uint8_t silently constrained a configuration-driven run fanout to eight;
    // retain a loud bound at the actual representation limit.
    if (values.size() > 64) {
        LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
            axiom::DiagnosticPrintf(log,
                         "[trlmap] FATAL RemoveMatchingBatchFromLevel: %zu remove-values "
                         "exceeds the 64 that consumed_mask can track; routes for the extras "
                         "would be silently retained against deleted buckets (level=%u)\n",
                         values.size(), level_idx);
        });
        fail_invariant("trl-dense-remove-value-mask-overflow");
    }
    bool any_here = false;
    for (size_t i = 0; i < values.size(); ++i) {
        if (LevelForValue(lay.levels, values[i]) == level_idx) { any_here = true; break; }
    }
    if (!any_here) return;

    const auto item_less = [](const RemoveBatchItem& a,
                              const RemoveBatchItem& b) {
        return a.hash < b.hash;
    };
    // Provenance retirement and width refresh supply numeric hash order.
    // That is exactly routed item order: chunk/slot are the leading bsp bits,
    // lookahead is the following prefix, and hash resolves the suffix. Width
    // refresh therefore still visits full lookaheads monotonically per slot.
    // Retain sorting for the public arrival-order batch API, but do not pay an
    // O(n log n) comparison sort when the records are already canonical.
    if (!presorted && !std::is_sorted(items.begin(), items.end(), item_less))
        std::sort(items.begin(), items.end(), item_less);

    constexpr size_t kDenseRemoveThreshold = 8;
    size_t g = range_begin;
    while (g < range_end) {
        size_t ge = g;
        const uint64_t cidx = item_chunk(items[g]);
        while (ge < range_end && item_chunk(items[ge]) == cidx) ++ge;

        // Per-hash redirect-aware fallback (staging routing/locking, retries).
        auto fallback = [&]() {
          try {
            for (size_t i = g; i < ge; ++i) {
                std::unordered_map<uint16_t, int> m;
                for (size_t vi = 0; vi < values.size(); ++vi) {
                    if (items[i].consumed_mask & (uint64_t{1} << vi)) continue;
                    if (LevelForValue(lay.levels, values[vi]) != level_idx) continue;
                    m[values[vi]]++;
                }
                if (!m.empty()) RemoveMatchingFromLevel(lay, level_idx, items[i].hash, m);
            }
          } catch (const std::bad_alloc&) {
            // No dense chunk owner remains here. Each scalar call either
            // completed or unwound its own pins/lock before propagation.
            DiagnosticScope diagnostics(diagnostics_.context());
            FailIoTerminal(ENOMEM, "trl-dense-remove-fallback-allocation", io_retry_owner_);
          }
        };
        if (!refresh_full_width && ge - g < kDenseRemoveThreshold) {
            fallback();
            g = ge;
            continue;
        }

        bool redirected = MigrationTracks(lay, mig, cidx) &&
                          MigrationAuthority(lay, mig, cidx) == 0;
        ChunkReadLock chunk_lock;
        if (!redirected) {
            chunk_lock.Lock(st.storage->lock_bitmap, cidx - st.baseChunk);
            if (MigrationTracks(lay, mig, cidx) && MigrationAuthority(lay, mig, cidx) == 0) {
                chunk_lock.Reset();
                redirected = true;
            }
        }
        if (redirected) {
            fallback();
            g = ge;
            continue;
        }
        Chunk* loaded_chunk = LoadLevelChunk(st, cidx);
        if (loaded_chunk == nullptr) {
            g = ge;
            continue;
        }
        Chunk& chunk = *loaded_chunk;
        if (chunk.elementCount == 0) {
            if (std::any_of(chunk.bitmap.begin(), chunk.bitmap.end(), [](uint8_t byte) { return byte != 0; }))
                fail_invariant("trl-dense-remove-occupied-slot-without-entries");
            g = ge;
            continue;
        }
        if (chunk.entries_handle == 0 || bpe == 0 || laBits > 56 || vBits > 16 ||
            (static_cast<size_t>(chunk.elementCount) * bpe + 7) / 8 > TrlChunkEntriesCapacity(chunk))
            fail_invariant("trl-dense-remove-invalid-packed-extent");
        std::optional<EntriesPin> entries(std::in_place, chunk.entries_handle);
        uint8_t* arr = entries->ptr;
        if (!arr) fail_invariant("trl-dense-remove-missing-packed-storage");
        if (!ValidateChunkLocked(chunk, bpe, "remove-batch-pre", cidx, diagnostics_.context())) {
            fail_invariant("trl-dense-remove-pre-validation");
        }
        const uint32_t ec = chunk.elementCount;

        if (refresh_full_width) {
            if (!st.cfg.alt_width_active || st.cfg.alt_width > laBits)
                fail_invariant("trl-dense-refresh-invalid-width-epoch");
            // Point refresh. Readers already take this chunk lock (GetByHashWithLayout),
            // so moving one entry inside its run is atomic with respect to lookup and
            // needs neither a successor chunk buffer nor a whole-chunk repack.
            //
            // Each run stays [old-width prefix][full-width suffix]. Consuming the first
            // strict old-prefix match and moving its full-width replacement to the tail
            // prevents a later alias-equivalent request from selecting it twice.
            auto locate_run = [&](uint32_t slotBit, uint32_t* runBegin,
                                  uint32_t* runEnd) -> bool {
                if (((chunk.bitmap[slotBit / 8] >> (slotBit % 8)) & 1u) == 0)
                    return false;
                uint32_t ordinal = 0;
                const uint32_t wholeBytes = slotBit / 8;
                for (uint32_t bi = 0; bi < wholeBytes; ++bi)
                    ordinal += static_cast<uint32_t>(PopCount8(chunk.bitmap[bi]));
                const uint32_t rem = slotBit % 8;
                if (rem != 0)
                    ordinal += static_cast<uint32_t>(PopCount8(
                        static_cast<uint8_t>(chunk.bitmap[wholeBytes] & ((1u << rem) - 1))));
                uint32_t seen = 0;
                uint32_t begin = 0;
                for (uint32_t ei = 0; ei < ec; ++ei) {
                    const bool end = UnpackBits(arr, static_cast<size_t>(ei) * bpe, 1) != 0;
                    if (!end) continue;
                    if (seen == ordinal) {
                        *runBegin = begin;
                        *runEnd = ei + 1;
                        return true;
                    }
                    ++seen;
                    begin = ei + 1;
                }
                fail_invariant("trl-dense-refresh-missing-packed-run");
                return false; // FailInvariant always throws or aborts.
            };

            size_t req = g;
            while (req < ge) {
                size_t reqEnd = req + 1;
                const uint32_t reqBitOff = item_bit_off(items[req]);
                while (reqEnd < ge &&
                       item_bit_off(items[reqEnd]) == reqBitOff)
                    ++reqEnd;
                uint32_t runBegin = 0, runEnd = 0;
                if (locate_run(reqBitOff, &runBegin, &runEnd)) {
                    for (size_t ri = req; ri < reqEnd; ++ri) {
                        const uint64_t requestLa = item_lookahead(items[ri]);
                        int match = -1;
                        uint64_t matchValue = 0;
                        for (uint32_t ei = runBegin; ei < runEnd; ++ei) {
                            const size_t ebo = static_cast<size_t>(ei) * bpe;
                            const uint64_t laE = laBits > 0
                                ? UnpackBits(arr, ebo + 1, laBits) : 0;
                            const uint64_t vLocal =
                                UnpackBits(arr, ebo + 1 + laBits, vBits);
                            if (vLocal >= st.value_widths.size() ||
                                static_cast<uint64_t>(st.cfg.valueMin) + vLocal > st.cfg.valueMax)
                                fail_invariant("trl-dense-refresh-value-out-of-range");
                            const uint16_t v =
                                static_cast<uint16_t>(st.cfg.valueMin + vLocal);
                            bool wanted = false;
                            for (uint16_t want : values) wanted = wanted || want == v;
                            const uint8_t oldWidth = st.cfg.alt_width;
                            const uint64_t oldPrefix = oldWidth == 0
                                ? 0 : requestLa >> (laBits - oldWidth);
                            if (wanted && laE == oldPrefix) {
                                match = static_cast<int>(ei);
                                matchValue = vLocal;
                                break;
                            }
                        }
                        if (match < 0) continue;
                        const uint32_t mi = static_cast<uint32_t>(match);
                        if (mi + 1 < runEnd) {
                            ShiftBitsLeft(arr, static_cast<size_t>(mi + 1) * bpe,
                                          static_cast<size_t>(mi) * bpe,
                                          static_cast<size_t>(runEnd - mi - 1) * bpe);
                            PackBits(arr, static_cast<size_t>(runEnd - 2) * bpe, 0, 1);
                        }
                        const size_t tail = static_cast<size_t>(runEnd - 1) * bpe;
                        PackBits(arr, tail, 1, 1);
                        if (laBits > 0) PackBits(arr, tail + 1, requestLa, laBits);
                        PackBits(arr, tail + 1 + laBits, matchValue, vBits);
                        for (size_t vi = 0; vi < values.size(); ++vi)
                            if (values[vi] == st.cfg.valueMin + matchValue) {
                                items[ri].consumed_mask |= uint64_t{1} << vi;
                                break;
                            }
                    }
                }
                req = reqEnd;
            }
            entries.reset();
            if (!ValidateChunkLocked(chunk, bpe, "refresh-point-post", cidx, diagnostics_.context()))
                fail_invariant("trl-dense-refresh-post-validation");
            g = ge;
            continue;
        }

        // One in-place linear repack: walk occupied slots in stream order,
        // dropping matched entries and compacting survivors left.
        uint32_t srcEntry = 0, dstEntry = 0;
        size_t ni = g;
        uint64_t drops = 0;
        for (uint32_t slotBit = 0; slotBit < kTrlSlotsPerChunk && srcEntry < ec; ++slotBit) {
            // All requests settled: move the untouched tail in one shift.
            if (ni >= ge) {
                if (dstEntry != srcEntry) {
                    const size_t tailBits = (static_cast<size_t>(ec) - srcEntry) * bpe;
                    if (tailBits > 0) {
                        ShiftBitsLeft(arr, static_cast<size_t>(srcEntry) * bpe,
                                      static_cast<size_t>(dstEntry) * bpe, tailBits);
                    }
                    dstEntry += ec - srcEntry;
                } else {
                    dstEntry = ec;
                }
                srcEntry = ec;
                break;
            }
            const bool occupied = ((chunk.bitmap[slotBit / 8] >> (slotBit % 8)) & 1u) != 0;
            size_t ne = ni;
            while (ne < ge && item_bit_off(items[ne]) == slotBit) ++ne;
            if (!occupied) {
                ni = ne;  // nothing routed here; requests conservatively unmet
                continue;
            }
            const bool hasRemoves = ne > ni;
            if (!hasRemoves) {
                // Run is unmodified. Find its extent (continuation-bit scan),
                // then either skip it (no gap ahead) or bulk-shift the whole
                // run left in one op when earlier drops opened a gap — instead
                // of clearing+repacking each entry field-by-field. Interior
                // continuation=0 and the runend=1 are carried verbatim by the
                // shift, so no runend fixup is needed.
                const uint32_t runStart = srcEntry;
                bool terminated = false;
                while (srcEntry < ec) {
                    const size_t ebo = static_cast<size_t>(srcEntry) * bpe;
                    const uint8_t cont = (arr[ebo / 8] >> (ebo % 8)) & 1u;
                    ++srcEntry;
                    if (cont) { terminated = true; break; }
                }
                if (!terminated) fail_invariant("trl-dense-remove-unterminated-untouched-run");
                if (dstEntry != runStart) {
                    ShiftBitsLeft(arr, static_cast<size_t>(runStart) * bpe,
                                  static_cast<size_t>(dstEntry) * bpe,
                                  static_cast<size_t>(srcEntry - runStart) * bpe);
                }
                dstEntry += srcEntry - runStart;
                ni = ne;
                continue;
            }
            uint32_t keptInRun = 0;
            size_t lastKeptBit = 0;
            bool runDone = false;
            while (!runDone) {
                if (srcEntry >= ec) {
                    // Same class as the PutHashBatch underrun: this slot's bitmap bit has
                    // no runend left. Printing and breaking left `runDone` false, fell
                    // through to the keep/clear logic and carried on to the next slot,
                    // so one fault became a stream of identical lines and the structure
                    // kept degrading. Abort at the fault site with the skew shape.
                    uint32_t bitmapOnes = 0;
                    for (size_t bi = 0; bi < axiom::kTrlChunkBitmapBytes; ++bi)
                        bitmapOnes += static_cast<uint32_t>(__builtin_popcount(chunk.bitmap[bi]));
                    uint32_t contOnes = 0;
                    for (uint32_t j = 0; j < ec; ++j)
                        contOnes += static_cast<uint32_t>(
                            UnpackBits(arr, static_cast<size_t>(j) * bpe, 1));
                    LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
                        axiom::DiagnosticPrintf(log,
                                     "[trlmap] FATAL RemoveRoutesBatch stream underrun: chunk=%llu "
                                     "slot=%u srcEntry=%u ec=%u keptInRun=%u dstEntry=%u "
                                     "bitmapOnes=%u contOnes=%u skew=%d\n",
                                     static_cast<unsigned long long>(cidx), slotBit, srcEntry, ec,
                                     keptInRun, dstEntry, bitmapOnes, contOnes,
                                     static_cast<int>(bitmapOnes) - static_cast<int>(contOnes));
                    });
                    LogDiagnostic(axiom::LogLevel::Info, "routing", [&](std::ostream& log) {
                        axiom::DiagnosticPrintf(log,
                                     "[trlmap] rerun with AXIOM_TRLMAP_VALIDATE=1 to name the "
                                     "mutation that created the skew\n");
                    });
                    fail_invariant("trl-dense-remove-stream-underrun");
                }
                const size_t sbo = static_cast<size_t>(srcEntry) * bpe;
                const uint64_t cont = UnpackBits(arr, sbo, 1);
                uint64_t laE = laBits > 0 ? UnpackBits(arr, sbo + 1, laBits) : 0;
                const uint64_t vLocal = UnpackBits(arr, sbo + 1 + laBits, vBits);
                if (vLocal >= st.value_widths.size() ||
                    static_cast<uint64_t>(st.cfg.valueMin) + vLocal > st.cfg.valueMax ||
                    st.value_widths[static_cast<size_t>(vLocal)] > laBits)
                    fail_invariant("trl-dense-remove-value-out-of-range");
                ++srcEntry;
                if (cont == 1) runDone = true;
                bool drop = false;
                if (hasRemoves) {
                    const uint16_t v = static_cast<uint16_t>(st.cfg.valueMin + vLocal);
                    const uint8_t w = st.value_widths[static_cast<size_t>(vLocal)];
                    for (size_t k = ni; k < ne; ++k) {
                        // Repeated logical values are real: two recovery
                        // fragments can share the stable bottom identity. Pick
                        // an unconsumed occurrence for this request rather than
                        // permanently binding the packed value to values[0].
                        int vbit = -1;
                        for (size_t vi = 0; vi < values.size(); ++vi) {
                            if (values[vi] == v &&
                                (items[k].consumed_mask &
                                 (uint64_t{1} << vi)) == 0) {
                                vbit = static_cast<int>(vi);
                                break;
                            }
                        }
                        if (vbit < 0) continue;
                            const uint64_t requestLa =
                                item_lookahead(items[k]);
                            // Inline refreshes arrive in bounded merge-stream batches, so
                            // they must identify the resident entry using the transition's
                            // old-or-full lookahead match. The former commit-time whole-
                            // generation pass could pair requests with anonymous entries
                            // because it held the complete multiset at once; doing that in
                            // successive batches would repeatedly rewrite the front of a
                            // run and leave later resident entries at the old width.
                            if (!LaMatches(laE, requestLa, laBits, w,
                                           st.cfg.alt_width,
                                           st.cfg.alt_width_active)) continue;
                            items[k].consumed_mask |=
                                uint64_t{1} << static_cast<unsigned>(vbit);
                            if (refresh_full_width) {
                                // One request consumes one entry. Rewriting in place keeps
                                // slot/run multiplicity unchanged and cannot touch another
                                // alias match. If old and full encodings happen to be equal,
                                // this is an intentional idempotent refresh.
                                laE = requestLa;
                            } else {
                                drop = true;
                            }
                            break;
                    }
                }
                if (drop) {
                    ++drops;
                    continue;
                }
                const size_t dbo = static_cast<size_t>(dstEntry) * bpe;
                if (dstEntry != srcEntry - 1) {
                    PackBits(arr, dbo, 0, 1);
                    if (laBits > 0) PackBits(arr, dbo + 1, laE, laBits);
                    PackBits(arr, dbo + 1 + laBits, vLocal, vBits);
                } else {
                    // In place: clear the cont bit (runend re-set below). A
                    // refresh has no drops, so this is its usual path; persist
                    // the newly witnessed full-width lookahead as well.
                    arr[dbo / 8] &= static_cast<uint8_t>(~(1u << (dbo % 8)));
                    if (refresh_full_width && laBits > 0)
                        PackBits(arr, dbo + 1, laE, laBits);
                }
                lastKeptBit = dbo;
                ++dstEntry;
                ++keptInRun;
            }
            if (keptInRun > 0) {
                arr[lastKeptBit / 8] |= static_cast<uint8_t>(1u << (lastKeptBit % 8));
            } else {
                chunk.bitmap[slotBit / 8] &= static_cast<uint8_t>(~(1u << (slotBit % 8)));
            }
            ni = ne;
        }
        // Conservation: survivors + drops must equal what was here. A repack
        // that loses more than it dropped is permanent route loss.
        if (dstEntry + drops != ec) {
            LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
                log << "[trlmap] FATAL remove-repack lost entries: chunk=" << cidx
                          << " old=" << ec << " drops=" << drops << " kept=" << dstEntry
                          << " level=" << level_idx << std::endl;
            });
            fail_invariant("trl-dense-remove-conservation");
        }
        TrlStoreElementCount(chunk, dstEntry);
        if (drops > 0 && level_packed_entry_counts_ && level_idx < level_packed_entry_counts_len_) {
            level_packed_entry_counts_[level_idx].fetch_sub(drops, std::memory_order_relaxed);
        }
        entries.reset(); // Optional shrink may replace/free the old handle.
        if (drops > 0) MaybeShrinkChunkEntries(chunk, bpe, exact_shrink);
        if (!ValidateChunkLocked(chunk, bpe, "remove-batch-post", cidx, diagnostics_.context())) {
            fail_invariant("trl-dense-remove-post-validation");
        }
        g = ge;
    }
}

bool TRLMap::RefreshRoutesByHashBatch(const uint64_t* hashes, size_t n,
                                      uint16_t value) {
    if (n == 0) return true;
    if (!std::is_sorted(hashes, hashes + n)) return false;
    // Pin geometry while request consumption is tied to these chunks. A lazy
    // migration of another level shares neither their storage nor their locks.
    std::shared_lock<std::shared_mutex> freeze(width_freeze_);
    return RefreshRoutesBySortedHashBatchWidthFrozen(hashes, n, value);
}

bool TRLMap::RefreshRoutesBySortedHashBatchWidthFrozen(
    const uint64_t* hashes, size_t n, uint16_t value) {
    if (n == 0) return true;
    if (hashes == nullptr || !std::is_sorted(hashes, hashes + n)) return false;
    RcuReadGuard rcu;
    const Layout& lay = *rcu_dereference(layout_);
    const uint32_t li = LevelForValue(lay.levels, value);
    const bool use_staging =
        MigrationForLevel(lay, li) != nullptr && MigrationForLevel(lay, li)->lazy_regeneration_widen &&
        MigrationForLevel(lay, li)->modified_level == li;
    if (MigrationForLevel(lay, li) != nullptr && !MigrationForLevel(lay, li)->lazy_regeneration_widen) return false;
    if (use_staging) {
        PrepareLazyWidenParentsForHashesWidthFrozen(lay, li, hashes, n);
    }
    const LevelState& st = use_staging
        ? MigrationForLevel(lay, li)->staging_levels[li] : lay.levels[li];
    if (!st.cfg.RefreshesValue(value)) return false;
    const std::vector<uint16_t> values{value};
    RemoveBatchItems items;
    size_t begin = 0;
    while (begin < n) {
        const uint64_t first_local = st.cfg.bitSpacePower == 0
            ? 0 : (hashes[begin] >> (64 - st.cfg.bitSpacePower));
        const uint64_t first_slot = st.baseSlot + first_local;
        const uint64_t group_chunk = TrlSlotChunkIndex(first_slot);
        size_t end = begin;
        while (end < n) {
            const uint64_t local = st.cfg.bitSpacePower == 0
                ? 0 : (hashes[end] >> (64 - st.cfg.bitSpacePower));
            if (TrlSlotChunkIndex(st.baseSlot + local) != group_chunk) break;
            ++end;
        }
        items.clear();
        items.reserve(end - begin);
        for (size_t i = begin; i < end; ++i) {
            items.push_back(RemoveBatchItem{hashes[i], 0});
        }
        // All slots in this group belong to one physical chunk. Serialize only
        // that chunk's old-prefix/full-suffix frontier; other chunks continue
        // in parallel across merge partitions.
        std::lock_guard<std::mutex> refresh_chunk(
            value_width_refresh_locks_[group_chunk % kWidthRefreshLockStripes]);
        RemoveMatchingBatchFromLevel(lay, li, values, items,
                                     /*exact_shrink=*/false,
                                     /*refresh_full_width=*/true,
                                     /*range_begin=*/0,
                                     /*range_end=*/SIZE_MAX,
                                     /*presorted=*/false,
                                     use_staging ? &st : nullptr);
        for (const RemoveBatchItem& item : items) {
            if ((item.consumed_mask & 1u) == 0) {
                const uint64_t local = st.cfg.bitSpacePower == 0
                    ? 0 : (item.hash >> (64 - st.cfg.bitSpacePower));
                const uint64_t slot = st.baseSlot + local;
                LogDiagnostic(axiom::LogLevel::Info, "routing", [&](std::ostream& log) {
                    log << "[trl-refresh] unconsumed hash=" << item.hash
                              << " chunk=" << TrlSlotChunkIndex(slot)
                              << " slotbit=" << TrlSlotBitOffsetInChunk(slot)
                              << " la="
                              << ExtractLookahead(
                                     item.hash, st.cfg.bitSpacePower,
                                     st.cfg.lookaheadBits, lookaheadConsumed_)
                              << " alt=" << static_cast<unsigned>(st.cfg.alt_width)
                              << " full="
                              << static_cast<unsigned>(st.cfg.lookaheadBits)
                              << " group=" << (end - begin) << std::endl;
                });
                return false;
            }
            if (TrlValidateEnabled(diagnostics_.context())) {
                const auto cands = GetByHash(item.hash);
                if (std::find(cands.begin(), cands.end(), value) == cands.end()) {
                    LogDiagnostic(axiom::LogLevel::Info, "routing", [&](std::ostream& log) {
                        log << "[trl-refresh] rewritten route does not match full hash="
                                  << item.hash << " value=" << value << std::endl;
                    });
                    std::abort();
                }
            }
        }
        begin = end;
    }
    return true;
}

bool TRLMap::TransferLevelFingerprints(uint32_t source_level,
                                       uint32_t destination_level,
                                       uint16_t destination_value) {
    if (source_level == destination_level) return false;
    // Exclude geometry migrations for the complete preflight+move. Compaction
    // owns the consumed source level, so no new source inserts are permitted.
    std::unique_lock<std::shared_mutex> freeze(width_freeze_);

    uint8_t src_bsp = 0, src_la = 0, src_vb = 0;
    uint8_t dst_bsp = 0, dst_w = 0;
    uint32_t src_bpe = 0;
    uint64_t src_base_chunk = 0, src_chunk_count = 0;
    {
        RcuReadGuard rcu;
        const Layout& lay = *rcu_dereference(layout_);
        if ((MigrationForLevel(lay, source_level) != nullptr || MigrationForLevel(lay, destination_level) != nullptr) || source_level >= lay.levels.size() ||
            destination_level >= lay.levels.size()) return false;
        const LevelState& src = lay.levels[source_level];
        const LevelState& dst = lay.levels[destination_level];
        if (destination_value < dst.cfg.valueMin ||
            destination_value > dst.cfg.valueMax) return false;
        src_bsp = src.cfg.bitSpacePower;
        src_la = src.cfg.lookaheadBits;
        src_vb = src.cfg.valueBits;
        src_bpe = src.bitsPerEntry;
        src_base_chunk = src.baseChunk;
        src_chunk_count = src.chunkCount;
        dst_bsp = dst.cfg.bitSpacePower;
        const size_t dv = static_cast<size_t>(destination_value - dst.cfg.valueMin);
        if (dv >= dst.value_widths.size()) return false;
        dst_w = dst.value_widths[dv];
    }

    const uint32_t dst_known = static_cast<uint32_t>(dst_bsp) + dst_w;
    // Atomic refusal preflight from generation metadata. Width is a property
    // of a value generation, not an individual packed entry, so scanning every
    // entry here merely repeated the transfer's full source read. Checking the
    // complete configured value span is conservative for dormant values and
    // proves every entry reconstructible before the first source mutation.
    {
        RcuReadGuard rcu;
        const Layout& lay = *rcu_dereference(layout_);
        const LevelState& src = lay.levels[source_level];
        for (uint8_t w : src.value_widths) {
            if (static_cast<uint32_t>(src_bsp) + w < dst_known)
                return false;
        }
    }

    std::vector<uint64_t> fingerprints;
    std::vector<uint64_t> source_witnesses;
    uint64_t destination_entries_added = 0;
    const bool validate_transfer = TrlValidateEnabled(diagnostics_.context());
    for (uint64_t lc = 0; lc < src_chunk_count; ++lc) {
        uint64_t cidx = 0;
        uint32_t source_count = 0;
        fingerprints.clear();
        source_witnesses.clear();
        {
            RcuReadGuard rcu;
            const Layout& lay = *rcu_dereference(layout_);
            const LevelState& src = lay.levels[source_level];
            cidx = src_base_chunk + lc;
            LockLayoutChunk(lay, cidx);
            const Chunk* loaded_chunk = LoadLayoutChunk(lay, cidx);
            if (loaded_chunk != nullptr) {
                const Chunk& ch = *loaded_chunk;
                source_count = ch.elementCount;
                fingerprints.reserve(source_count);
                const uint8_t* a = ch.entries_handle ? PinEntries(ch.entries_handle) : nullptr;
                uint32_t ei = 0;
                for (uint32_t slot_bit = 0;
                     a != nullptr && slot_bit < kTrlSlotsPerChunk && ei < ch.elementCount;
                     ++slot_bit) {
                    if ((ch.bitmap[slot_bit / 8] & (1u << (slot_bit % 8))) == 0) continue;
                    // Chunks are global-layout storage.  Recover the hash's
                    // level-local quotient from the actual global slot; using
                    // a chunk-relative offset silently assumes baseSlot is
                    // chunk-aligned and is not the inverse of insertion.
                    const uint64_t global_slot =
                        cidx * kTrlSlotsPerChunk + slot_bit;
                    if (global_slot < src.baseSlot ||
                        global_slot >= src.baseSlot + src.slotCount) {
                        LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
                            log << "[trl-transfer] FATAL occupied slot outside source level"
                                      << std::endl;
                        });
                        std::abort();
                    }
                    const uint64_t local_slot = global_slot - src.baseSlot;
                    for (;;) {
                        const size_t bo = static_cast<size_t>(ei) * src_bpe;
                        const uint64_t cont = UnpackBits(a, bo, 1);
                        const uint64_t la = src_la ? UnpackBits(a, bo + 1, src_la) : 0;
                        const uint64_t vl =
                            UnpackBits(a, bo + 1 + src_la, src_vb);
                        const uint8_t w = src.value_widths[vl];
                        const uint32_t known = static_cast<uint32_t>(src_bsp) + w;
                        uint64_t prefix = local_slot;
                        if (w != 0) {
                            // Insertion stores the top w extracted bits
                            // right-aligned in the physical lookahead field
                            // (the unused high field bits are zero).  Thus the
                            // packed value itself is the witnessed suffix of
                            // the quotient; no field-width shift belongs in
                            // the inverse mapping.
                            const uint64_t witnessed =
                                w >= 64 ? la : (la & ((uint64_t{1} << w) - 1));
                            prefix = (prefix << w) | witnessed;
                        }
                        if (known >= dst_known) {
                            // Preserve the complete source predicate for the
                            // reconstruction invariant.  A destination prefix
                            // may be shorter; filling its discarded suffix
                            // with zero and probing the stronger source would
                            // be an invalid test and can reject a correct
                            // transfer.
                            if (validate_transfer) {
                                source_witnesses.push_back(known == 64
                                    ? prefix : (prefix << (64 - known)));
                            }
                            // Discard only low bits the destination does not
                            // compare. The retained prefix is exact.
                            const uint32_t drop = known - dst_known;
                            const uint64_t p = drop == 0 ? prefix : (prefix >> drop);
                            fingerprints.push_back(dst_known == 64
                                ? p : (p << (64 - dst_known)));
                        } else {
                            // The complete preflight above makes this
                            // unreachable. Never manufacture branch variants:
                            // those are duplicate debt, not a transfer.
                            std::abort();
                        }
                        ++ei;
                        if (cont != 0 || ei == ch.elementCount) break;
                    }
                }
                if (a != nullptr) ReleaseEntries(ch.entries_handle);
            }
            UnlockLayoutChunk(lay, cidx);
        }
        if (fingerprints.empty()) continue;
        // Preserve predicate multiplicity. Identical packed predicates may
        // represent distinct physical KVs; deletion must be able to retire
        // one instance without removing the other key's route.
        std::sort(fingerprints.begin(), fingerprints.end());
        if (validate_transfer) {
            RcuReadGuard verify_rcu;
            const Layout& verify_lay = *rcu_dereference(layout_);
            for (uint64_t fp : source_witnesses) {
                const auto cands = GetByHash(fp);
                bool source_match = false;
                for (uint16_t cand : cands) {
                    if (LevelForValue(verify_lay.levels, cand) == source_level) {
                        source_match = true;
                        break;
                    }
                }
                if (!source_match) {
                    LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
                        log << "[trl-transfer] FATAL reconstructed fingerprint "
                                     "does not match its source fp=" << fp
                                  << " source_chunk=" << cidx << std::endl;
                    });
                    std::abort();
                }
            }
        }
        {
            const uint64_t before = destination_level < level_packed_entry_counts_len_
                ? level_packed_entry_counts_[destination_level].load(
                      std::memory_order_relaxed)
                : 0;
            // Transfer's bounded source-chunk scratch is sorted immediately
            // above. Re-running the eight-pass radix sort
            // here read and wrote the entire transfer a second time while the
            // source level remained unavailable to producers.
            PutHashBatchDirect(fingerprints.data(), fingerprints.size(),
                               destination_value, std::string(), false, false,
                               true, true, false);
            const uint64_t after = destination_level < level_packed_entry_counts_len_
                ? level_packed_entry_counts_[destination_level].load(
                      std::memory_order_relaxed)
                : before;
            destination_entries_added += after > before ? after - before : 0;
        }

        if (validate_transfer) {
            for (uint64_t fp : fingerprints) {
                const auto cands = GetByHash(fp);
                if (std::find(cands.begin(), cands.end(), destination_value) ==
                    cands.end()) {
                    LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
                        log << "[trl-transfer] FATAL destination publication lost fp="
                                  << fp << " source_chunk=" << cidx << std::endl;
                    });
                    std::abort();
                }
            }
        }

        // Destination routes are visible before this source chunk disappears.
        RcuReadGuard rcu;
        const Layout& lay = *rcu_dereference(layout_);
        LockLayoutChunk(lay, cidx);
        Chunk& ch = ChunkAt(lay, cidx);
        if (ch.entries_handle != 0) TrlEntriesFree(ch.entries_handle);
        TrlStoreEntriesHandle(ch, 0);
        TrlChunkSetEntriesCapacity(ch, 0);
        TrlStoreElementCount(ch, 0);
        ch.bitmap = {};
        UnlockLayoutChunk(lay, cidx);
        if (source_count != 0 && source_level < level_packed_entry_counts_len_)
            level_packed_entry_counts_[source_level].fetch_sub(
                source_count, std::memory_order_relaxed);
    }
    // Transfer bypasses the public insertion/removal APIs, so reconcile the
    // per-value weights here. The source generation is consumed wholesale;
    // the destination delta is the actual packed-count increase.
    {
        RcuReadGuard rcu;
        const Layout& lay = *rcu_dereference(layout_);
        const LevelState& src = lay.levels[source_level];
        for (uint32_t v = src.cfg.valueMin; v <= src.cfg.valueMax; ++v) {
            if (v < kTrlMaxValueId)
                value_entries_[v].store(0, std::memory_order_relaxed);
        }
    }
    if (destination_entries_added != 0 && destination_value < kTrlMaxValueId)
        value_entries_[destination_value].fetch_add(
            destination_entries_added, std::memory_order_relaxed);
    return true;
}

bool TRLMap::CanTransferLevelFingerprints(uint32_t source_level,
                                          uint32_t destination_level,
                                          uint16_t destination_value) {
    if (source_level == destination_level) return false;
    std::shared_lock<std::shared_mutex> freeze(width_freeze_);
    RcuReadGuard rcu;
    const Layout& lay = *rcu_dereference(layout_);
    if ((MigrationForLevel(lay, source_level) != nullptr || MigrationForLevel(lay, destination_level) != nullptr) || source_level >= lay.levels.size() ||
        destination_level >= lay.levels.size()) return false;
    const LevelState& src = lay.levels[source_level];
    const LevelState& dst = lay.levels[destination_level];
    if (destination_value < dst.cfg.valueMin ||
        destination_value > dst.cfg.valueMax) return false;
    const size_t dv = static_cast<size_t>(destination_value - dst.cfg.valueMin);
    if (dv >= dst.value_widths.size()) return false;
    const uint32_t dst_known =
        static_cast<uint32_t>(dst.cfg.bitSpacePower) + dst.value_widths[dv];
    for (uint8_t w : src.value_widths) {
        if (static_cast<uint32_t>(src.cfg.bitSpacePower) + w < dst_known) {
            LogDiagnostic(axiom::LogLevel::Info, "routing", [&](std::ostream& log) {
                log << "[trl-transfer-preflight] source=" << source_level
                          << " destination=" << destination_level
                          << " src_bsp="
                          << static_cast<unsigned>(src.cfg.bitSpacePower)
                          << " src_width=" << static_cast<unsigned>(w)
                          << " dst_bsp="
                          << static_cast<unsigned>(dst.cfg.bitSpacePower)
                          << " dst_width=" << static_cast<unsigned>(dst.value_widths[dv])
                          << " dst_known=" << dst_known << " value="
                          << destination_value << std::endl;
            });
            return false;
        }
    }
    return true;
}

uint32_t TRLMap::MinLiveKnownBits(uint32_t level_idx) {
    std::shared_lock<std::shared_mutex> freeze(width_freeze_);
    RcuReadGuard rcu;
    const Layout& lay = *rcu_dereference(layout_);
    if (level_idx >= lay.levels.size()) return 0;
    const MigrationState* mig = MigrationForLevel(lay, level_idx);
    if (mig != nullptr && !mig->lazy_regeneration_widen) return 0;
    // A lazy widen changes one level only; every other level retains the same
    // store and encoding on both snapshots and remains directly scannable.
    if (mig != nullptr && mig->modified_level != level_idx) mig = nullptr;
    uint32_t minimum = 64;
    bool any = false;

    // The registry supplies a lower bound, NOT proof that any value is live.
    // Once a packed witness attains that bound, scanning the remaining routes
    // cannot improve the answer. A single-value level therefore needs one
    // witness instead of decoding billions of identical-width entries while
    // keeping a reclamation grace period open. Dead narrow registry values
    // still require the exact scan; diagnostics-grade value_entries_ counters
    // are deliberately not used to infer their absence.
    const auto registry_minimum = [](const LevelState& st) {
        uint32_t result = 64;
        for (uint8_t width : st.value_widths) {
            if (st.cfg.alt_width_active)
                width = std::min(width, st.cfg.alt_width);
            result = std::min<uint32_t>(
                result, static_cast<uint32_t>(st.cfg.bitSpacePower) + width);
        }
        return result;
    };
    const LevelState& old = lay.levels[level_idx];
    const uint32_t lower_bound = mig == nullptr
        ? registry_minimum(old)
        : std::min(registry_minimum(old),
                   registry_minimum(mig->staging_levels[level_idx]));
    const auto complete = [&] {
        return minimum == 0 || (any && minimum == lower_bound);
    };

    auto scan_chunk_locked = [&](const LevelState& st, uint64_t cidx) {
        const Chunk* loaded_chunk = LoadLevelChunk(st, cidx);
        if (loaded_chunk != nullptr) {
            const Chunk& ch = *loaded_chunk;
            const uint8_t* a = ch.entries_handle ? PinEntries(ch.entries_handle) : nullptr;
            for (uint32_t ei = 0; a != nullptr && ei < ch.elementCount; ++ei) {
                const size_t bo = static_cast<size_t>(ei) * st.bitsPerEntry;
                const uint64_t vl = UnpackBits(
                    a, bo + 1 + st.cfg.lookaheadBits, st.cfg.valueBits);
                if (vl >= st.value_widths.size()) {
                    ReleaseEntries(ch.entries_handle);
                    UnlockLevelChunk(st, cidx);
                    minimum = 0;
                    return;
                }
                const uint8_t width = st.cfg.alt_width_active
                    ? std::min(st.value_widths[vl], st.cfg.alt_width)
                    : st.value_widths[vl];
                minimum = std::min<uint32_t>(
                    minimum, static_cast<uint32_t>(st.cfg.bitSpacePower) +
                                 width);
                any = true;
                if (complete()) break;
            }
            if (a != nullptr) ReleaseEntries(ch.entries_handle);
        }
    };
    auto scan_chunk = [&](const LevelState& st, uint64_t cidx) {
        LockLevelChunk(st, cidx);
        scan_chunk_locked(st, cidx);
        UnlockLevelChunk(st, cidx);
    };

    if (mig == nullptr) {
        for (uint64_t lc = 0; lc < old.chunkCount && !complete(); ++lc)
            scan_chunk(old, old.baseChunk + lc);
        return any ? minimum : 0;
    }

    const LevelState& staged = mig->staging_levels[level_idx];
    if (mig->lazy_narrow) {
        for (uint64_t lc = 0; lc < old.chunkCount && !complete(); lc += 2) {
            const uint64_t first = old.baseChunk + lc;
            LockLevelChunk(old, first);
            LockLevelChunk(old, first + 1);
            const bool authoritative = MigrationAuthority(lay, mig, first) != 0;
            if (authoritative) {
                scan_chunk_locked(old, first);
                if (!complete()) scan_chunk_locked(old, first + 1);
            }
            UnlockLevelChunk(old, first + 1);
            UnlockLevelChunk(old, first);
            if (!authoritative) scan_chunk(staged, staged.baseChunk + lc / 2);
        }
        return any ? minimum : 0;
    }
    const uint32_t delta =
        staged.cfg.bitSpacePower - old.cfg.bitSpacePower;
    if (delta >= 63) std::abort();
    const uint64_t fanout = uint64_t{1} << delta;
    for (uint64_t lc = 0; lc < old.chunkCount && !complete(); ++lc) {
        const uint64_t old_chunk = old.baseChunk + lc;
        if (MigrationAuthority(lay, mig, old_chunk) != 0) {
            scan_chunk(old, old_chunk);
            continue;
        }
        const uint64_t first = staged.baseChunk + fanout * lc;
        for (uint64_t child = 0;
             child < fanout && !complete(); ++child) {
            scan_chunk(staged, first + child);
        }
    }
    return any ? minimum : 0;
}

void TRLMap::RemoveRoutesByHashBatch(const uint64_t* hashes, size_t n,
                                     const std::vector<uint16_t>& values) {
    if (n == 0 || values.empty()) return;
    // Purge these values from the insert delta FIRST. A route-flip sweep retires
    // the input buckets and unlinks their files; a delta entry still naming one
    // would, on the next fold, resurrect a route to a run that no longer exists.
    // Doing it before the main removal keeps the window closed in the same order
    // the sweep already relies on.
    DeltaRemoveValues(hashes, n, values);
    // ONE read-side section for the WHOLE remove batch — deliberately NOT
    // sliced like PutHashBatch, and this is LOAD-BEARING for read safety:
    // removal matching is lookahead-lossy at each value's CURRENT registry
    // width, and the route-flip sweep's insert-before-remove protection only
    // covers victims aliased at the width in force when the inserts ran. A
    // governor widen completing MID-REMOVE decrements live widths, GROWING
    // the alias net — later removals can then take entries of keys never
    // covered by this merge's insert pass (measured: 4-97 unrecovered read
    // misses per 50M churn run when this batch was sliced 64k-wise). The
    // batch-length RCU section excludes RebuildLayoutForConfigs (its
    // synchronize_rcu waits for us), pinning widths for the whole batch.
    // Stall risk is bounded: the dense remove has no per-key ShiftBits storm
    // (the 45-65s stall was the PUT path's migration fallback, fixed by
    // slicing THERE), so this section runs ~0.1-3s per segment worst case.
    RemoveRoutesByHashBatchSection(hashes, n, values, false);
    // These values are being retired WHOLESALE (this is the route-flip sweep's
    // remove pass), so their live-entry weight is zero regardless of how many
    // individual matches the lossy per-hash removal made. Zeroing rather than
    // decrementing is deliberate: alias-width leftovers are stale routes to
    // deleted files, not live entries, and per-hash accounting would drift.
    for (uint16_t v : values)
        if (v < kTrlMaxValueId)
            value_entries_[v].store(0, std::memory_order_relaxed);
}

void TRLMap::RemoveRoutesByHashBatchIncremental(
    const uint64_t* hashes, size_t n, const std::vector<uint16_t>& values) {
    if (n == 0 || values.empty()) return;
    DeltaRemoveValues(hashes, n, values);
    RemoveRoutesByHashBatchSection(hashes, n, values, true);
}

uint64_t TRLMap::IncrementalRemovalScratchUpperBound(
    const std::vector<size_t>& hashes_per_value) {
    uint64_t total = 0;
    uint64_t largest = 0;
    for (size_t count : hashes_per_value) {
        const uint64_t n = static_cast<uint64_t>(count);
        if (n > UINT64_MAX - total) return UINT64_MAX;
        total += n;
        largest = std::max(largest, n);
    }
    if (total > UINT64_MAX / sizeof(RemoveBatchItem) ||
        largest > UINT64_MAX / sizeof(uint64_t))
        return UINT64_MAX;
    const uint64_t items = total * sizeof(RemoveBatchItem);
    const uint64_t radix = largest * sizeof(uint64_t);
    return radix > UINT64_MAX - items ? UINT64_MAX : items + radix;
}

uint8_t TRLMap::PublishedSourceWidth(const LevelState& level, uint16_t value,
                                    const DiagnosticContext& diagnostics) {
    if (value < level.cfg.valueMin || value > level.cfg.valueMax) std::abort();
    const size_t local = static_cast<size_t>(value - level.cfg.valueMin);
    if (local >= level.value_widths.size()) std::abort();
    const uint8_t width = level.cfg.RefreshesValue(value)
        ? level.cfg.alt_width : level.value_widths[local];
    if (width > level.cfg.lookaheadBits) {
        diagnostics.Log(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
            axiom::DiagnosticPrintf(log, "[trlmap] FATAL invalid published source width value=%u width=%u full=%u\n",
                         static_cast<unsigned>(value), static_cast<unsigned>(width),
                         static_cast<unsigned>(level.cfg.lookaheadBits));
        });
        std::abort();
    }
    return width;
}

uint64_t TRLMap::FusePublishedDestinationWidthFrozen(
    const uint64_t* hashes, uint8_t* masks, size_t n,
    size_t mask_bytes, const std::vector<uint16_t>& values,
    uint16_t output_value, uint8_t* retained_actions,
    size_t insert_count, PublishedChunkLockStats* lock_stats) {
    if (n == 0 || hashes == nullptr || masks == nullptr ||
        mask_bytes < (values.size() + 7u) / 8u ||
        mask_bytes > (values.size() + 8u) / 8u || insert_count > n) {
        LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
            axiom::DiagnosticPrintf(log,
                         "[trlmap] FATAL invalid fused stable destination stream\n");
        });
        std::abort();
    }
#ifndef NDEBUG
    if (!std::is_sorted(hashes, hashes + n)) {
        LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
            axiom::DiagnosticPrintf(log,
                         "[trlmap] FATAL unsorted fused stable destination stream\n");
        });
        std::abort();
    }
#endif

    auto contributes = [&](size_t hash_index, size_t value_index) {
        return (masks[hash_index * mask_bytes + value_index / 8u] &
                static_cast<uint8_t>(1u << (value_index % 8u))) != 0;
    };
    auto consume = [&](size_t hash_index, size_t value_index) {
        masks[hash_index * mask_bytes + value_index / 8u] &=
            static_cast<uint8_t>(~(1u << (value_index % 8u)));
    };

    auto writer = RegisterLevelWriterWidthFrozen(output_value);
    RcuReadGuard rcu;
    const Layout& lay = *rcu_dereference(layout_);
    if (HasEagerMigrations(lay)) {
        LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
            axiom::DiagnosticPrintf(log,
                         "[trlmap] FATAL fused stable destination saw migration\n");
        });
        std::abort();
    }
    const uint32_t output_level = LevelForValue(lay.levels, output_value);
    if (output_level >= lay.levels.size()) std::abort();
    const bool use_staging =
        MigrationForLevel(lay, output_level) != nullptr && MigrationForLevel(lay, output_level)->lazy_regeneration_widen &&
        MigrationForLevel(lay, output_level)->modified_level == output_level;
    if (use_staging) {
        PrepareLazyWidenParentsForHashesWidthFrozen(
            lay, output_level, hashes, n);
    }
    const LevelState& st = use_staging
        ? MigrationForLevel(lay, output_level)->staging_levels[output_level]
        : lay.levels[output_level];
    const bool refresh_stable = st.cfg.RefreshesValue(output_value);
    const auto action = [&](size_t i) {
        return retained_actions == nullptr ? uint8_t{0} : retained_actions[i];
    };
    if (output_value < st.cfg.valueMin || output_value > st.cfg.valueMax ||
        (refresh_stable && (retained_actions == nullptr ||
                           st.cfg.alt_width > st.cfg.lookaheadBits))) {
        LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
            axiom::DiagnosticPrintf(log,
                         "[trlmap] FATAL fused stable destination lacks width epoch "
                         "level=%u value=%u\n",
                         output_level, static_cast<unsigned>(output_value));
        });
        std::abort();
    }

    std::vector<PublishedSourceEncoding> sources(values.size());
    std::vector<size_t> source_counts(values.size(), 0);
    std::vector<size_t> output_inputs;
    output_inputs.reserve(values.size());
    uint64_t total_sources = 0;
    for (size_t vi = 0; vi < values.size(); ++vi) {
        const uint32_t level = LevelForValue(lay.levels, values[vi]);
        if (level >= kTrlMaxLevels) std::abort();
        sources[vi].level = static_cast<uint16_t>(level);
        if (level != output_level) continue;
        sources[vi].width = PublishedSourceWidth(st, values[vi], diagnostics_.context());
        output_inputs.push_back(vi);
    }
    // Project provenance once instead of rescanning the entire batch once per
    // same-level input. The ordinary <=64-input case is one packed word.
    const bool word_projection = values.size() <= 64;
    uint64_t output_mask = 0;
    if (word_projection)
        for (size_t vi : output_inputs) output_mask |= UINT64_C(1) << vi;
    const auto output_sources = [&](size_t hi) -> uint64_t {
        if (word_projection)
            return __builtin_popcountll(detail::LoadPackedRouteWord(
                masks + hi * mask_bytes, 0, static_cast<unsigned>(values.size())) & output_mask);
        uint64_t count = 0;
        for (size_t vi : output_inputs) count += contributes(hi, vi);
        return count;
    };
    for (size_t hi = 0; hi < n; ++hi) {
        for (size_t byte = 0; byte < mask_bytes; ++byte) {
            uint8_t pending = masks[hi * mask_bytes + byte];
            while (pending != 0) {
                const size_t vi = byte * 8u + __builtin_ctz(static_cast<unsigned>(pending));
                pending &= static_cast<uint8_t>(pending - 1u);
                if (vi >= sources.size()) std::abort();
                if (sources[vi].level != output_level) continue;
                ++source_counts[vi];
                ++total_sources;
            }
        }
    }

    const bool all_sources_in_main =
        delta_entries_.load(std::memory_order_relaxed) == 0;
    if (!all_sources_in_main) {
        std::vector<uint64_t> delta_hashes;
        for (size_t vi : output_inputs) {
            if (source_counts[vi] == 0) continue;
            delta_hashes.clear();
            delta_hashes.reserve(source_counts[vi]);
            for (size_t hi = 0; hi < n; ++hi) {
                if (contributes(hi, vi)) delta_hashes.push_back(hashes[hi]);
            }
            const std::vector<uint16_t> one_value{values[vi]};
            DeltaRemoveValues(delta_hashes.data(), delta_hashes.size(),
                              one_value);
        }
    }

    const uint8_t bsp = st.cfg.bitSpacePower;
    const uint8_t la_bits = st.cfg.lookaheadBits;
    const uint8_t value_bits = st.cfg.valueBits;
    const uint8_t old_width = st.cfg.alt_width;
    const uint8_t insert_width = std::min<uint8_t>(
        st.value_widths[static_cast<size_t>(output_value - st.cfg.valueMin)], la_bits);
    const bool exact_result = !refresh_stable && retained_actions == nullptr && all_sources_in_main;
    const uint32_t bpe = st.bitsPerEntry;
    const detail::PackedRouteRunCopyLayout run_copy_layout(bpe);
    const uint64_t route_base = st.baseSlot;
    const uint64_t output_local =
        static_cast<uint64_t>(output_value - st.cfg.valueMin);
    const uint64_t la_mask = la_bits == 0
        ? 0ULL : (la_bits >= 64 ? ~0ULL : ((1ULL << la_bits) - 1ULL));
    const uint64_t value_mask = value_bits >= 64
        ? ~0ULL : ((1ULL << value_bits) - 1ULL);

    auto route = [&](uint64_t hash, uint64_t* chunk_idx,
                     uint32_t* slot_bit, uint64_t* lookahead) {
        const uint64_t local = bsp == 0 ? 0 : hash >> (64 - bsp);
        const uint64_t slot = route_base + local;
        *chunk_idx = TrlSlotChunkIndex(slot);
        *slot_bit = static_cast<uint32_t>(TrlSlotBitOffsetInChunk(slot));
        if (lookahead != nullptr) {
            *lookahead = ExtractLookahead(
                hash, bsp, la_bits, lookaheadConsumed_);
        }
    };

    uint64_t inserted = 0;
    uint64_t level_drops = 0;
    size_t group_begin = 0;
    while (group_begin < n) {
        uint64_t group_chunk = 0;
        uint32_t ignored_slot = 0;
        route(hashes[group_begin], &group_chunk, &ignored_slot, nullptr);
        size_t group_end = group_begin + 1;
        size_t group_inserts = action(group_begin) == 0 ? 1 : 0;
        uint64_t group_sources = output_sources(group_begin);
        while (group_end < n) {
            uint64_t next_chunk = 0;
            route(hashes[group_end], &next_chunk, &ignored_slot, nullptr);
            if (next_chunk != group_chunk) break;
            group_inserts += action(group_end) == 0;
            group_sources += output_sources(group_end);
            ++group_end;
        }

        LockLevelChunkProfiled(st, group_chunk, lock_stats);
        const auto chunk_lock_acquired = std::chrono::steady_clock::now();
        auto unlock_chunk = [&] {
            if (lock_stats != nullptr) {
                lock_stats->hold_ns += static_cast<uint64_t>(
                    std::chrono::duration_cast<std::chrono::nanoseconds>(
                        std::chrono::steady_clock::now() -
                        chunk_lock_acquired).count());
            }
            UnlockLevelChunk(st, group_chunk);
        };
        if (!LevelChunkSegmentAttached(st, group_chunk) &&
            EnsureLevelSegment(st, group_chunk) == nullptr) {
            unlock_chunk();
            LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
                axiom::DiagnosticPrintf(log,
                             "[trlmap] FATAL cannot attach fused destination "
                             "chunk=%llu\n",
                             static_cast<unsigned long long>(group_chunk));
            });
            std::abort();
        }
        Chunk& chunk = LevelChunkAt(st, group_chunk);
        if (!ValidateChunkLocked(chunk, bpe, "published-fused-pre",
                                 group_chunk, diagnostics_.context())) {
            std::abort();
        }
        const uint32_t old_count = chunk.elementCount;
        if (group_inserts > UINT32_MAX - old_count) {
            unlock_chunk();
            LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
                axiom::DiagnosticPrintf(log,
                             "[trlmap] FATAL fused destination chunk overflow "
                             "chunk=%llu old=%u add=%zu\n",
                             static_cast<unsigned long long>(group_chunk),
                             old_count, group_inserts);
            });
            std::abort();
        }
        const uint32_t upper_count =
            old_count + static_cast<uint32_t>(group_inserts);
        if (upper_count == 0) {
            unlock_chunk();
            LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
                axiom::DiagnosticPrintf(log,
                             "[trlmap] FATAL empty fused destination chunk\n");
            });
            std::abort();
        }
        if (exact_result && group_sources > old_count) std::abort();
        const uint32_t allocation_count = exact_result
            ? upper_count - static_cast<uint32_t>(group_sources) : upper_count;
        const size_t new_heap = HeapAllocationSize(allocation_count, bpe);
        const uint64_t new_handle = TrlEntriesAlloc(new_heap);
        if (new_handle == 0) {
            unlock_chunk();
            LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
                axiom::DiagnosticPrintf(log,
                             "[trlmap] fused destination allocation failed "
                             "chunk=%llu entries=%u\n",
                             static_cast<unsigned long long>(group_chunk),
                             upper_count);
            });
            // Earlier chunks are already published and their packed counts
            // settled. This chunk still owns its original entries/bitmap and
            // has no borrowed pin. Keep the conservative value precharge and
            // caller's destination debt until terminal routing retirement;
            // neither retrying the batch nor rolling it back is safe.
            FailIoTerminal(ENOMEM, "trl-fused-destination-allocation", io_retry_owner_);
        }
        uint8_t* dst = PinEntries(new_handle);
        const uint8_t* src = chunk.entries_handle == 0
            ? nullptr : PinEntries(chunk.entries_handle);
        uint32_t src_entry = 0;
        uint32_t dst_entry = 0;
        uint64_t drops = 0;
        size_t request_pos = group_begin;

        auto emit = [&](uint64_t lookahead, uint64_t entry_value) {
            if (dst_entry >= allocation_count) std::abort();
            const size_t bit = static_cast<size_t>(dst_entry) * bpe;
            const uint64_t packed =
                ((lookahead & la_mask) << 1) |
                ((entry_value & value_mask) << (1 + la_bits));
            if (bpe <= 64) {
                PackBits(dst, bit, packed, bpe);
            } else {
                PackBits(dst, bit, 0, 1);
                PackBits(dst, bit + 1, lookahead, la_bits);
                PackBits(dst, bit + 1 + la_bits, entry_value, value_bits);
            }
            ++dst_entry;
        };

        // The fused frontier mutates only slots named by its output stream.
        // Resident runs between two requested slots are bit-identical in the
        // replacement chunk. Walk requests (not all 4096 slots), count the
        // intervening occupied slots from the bitmap, advance over exactly
        // that many packed runends, and copy the entire immutable interval in
        // one operation. This retains the atomic old-chunk/new-chunk swap and
        // still decodes every entry in a slot whose witnesses can change.
        uint32_t old_slot_cursor = 0;
        auto count_old_runs_before = [&](uint32_t end_slot) {
            uint32_t count = 0;
            uint32_t slot = old_slot_cursor;
            while (slot < end_slot) {
                const uint32_t word_idx = slot >> 6;
                uint64_t word = 0;
                std::memcpy(&word, &chunk.bitmap[word_idx * 8],
                            sizeof(word));
                const uint32_t begin_bit = slot & 63u;
                word &= ~uint64_t{0} << begin_bit;
                const uint32_t word_end = std::min<uint32_t>(
                    end_slot, (word_idx + 1u) << 6);
                const uint32_t end_bit = word_end & 63u;
                if (end_bit != 0)
                    word &= (uint64_t{1} << end_bit) - 1u;
                count += static_cast<uint32_t>(__builtin_popcountll(word));
                slot = word_end;
            }
            old_slot_cursor = end_slot;
            return count;
        };
        auto copy_old_runs = [&](uint32_t run_count, uint32_t slot_bit) {
            if (run_count == 0) return;
            const uint32_t run_begin = src_entry;
            if (dst_entry > allocation_count) std::abort();
            const uint32_t room = allocation_count - dst_entry;
            uint32_t completed = 0;
            if (run_copy_layout.supported()) {
                const auto span = detail::CopyPackedRouteRuns(
                    dst, static_cast<size_t>(dst_entry) * bpe,
                    src, static_cast<size_t>(src_entry) * bpe,
                    std::min(old_count - src_entry, room), run_count, run_copy_layout);
                src_entry += span.entries;
                completed = span.runends;
            } else {
                while (src_entry < old_count && completed < run_count) {
                    const size_t bit = static_cast<size_t>(src_entry) * bpe;
                    completed += static_cast<uint32_t>(
                        (src[bit >> 3] >> (bit & 7u)) & 1u);
                    ++src_entry;
                }
            }
            if (completed != run_count) {
                std::fprintf(
                    stderr,
                    "[trlmap] FATAL fused interval underrun chunk=%llu "
                    "slot=%u wanted-runs=%u found=%u old=%u\n",
                    static_cast<unsigned long long>(group_chunk), slot_bit,
                    run_count, completed, old_count);
                std::abort();
            }
            const uint32_t interval_count = src_entry - run_begin;
            if (interval_count > room) std::abort();
            if (!run_copy_layout.supported())
                CopyBitsAcross(
                    dst, static_cast<size_t>(dst_entry) * bpe,
                    src, static_cast<size_t>(run_begin) * bpe,
                    static_cast<size_t>(interval_count) * bpe);
            dst_entry += interval_count;
        };

        while (request_pos < group_end) {
            uint64_t routed_chunk = 0;
            uint32_t slot_bit = 0;
            route(hashes[request_pos], &routed_chunk, &slot_bit, nullptr);
            if (routed_chunk != group_chunk) std::abort();
            copy_old_runs(count_old_runs_before(slot_bit), slot_bit);

            const size_t request_begin = request_pos;
            while (request_pos < group_end) {
                uint64_t request_chunk = 0;
                uint32_t request_slot = 0;
                route(hashes[request_pos], &request_chunk,
                      &request_slot, nullptr);
                if (request_slot != slot_bit) break;
                ++request_pos;
            }
            const size_t request_end = request_pos;
            const bool occupied =
                ((chunk.bitmap[slot_bit / 8] >> (slot_bit % 8)) & 1u) != 0;
            if (!occupied && request_begin == request_end) continue;

            bool mutate_old = false;
            for (size_t hi = request_begin;
                 hi < request_end && !mutate_old; ++hi) {
                if (action(hi) == 1) {
                    mutate_old = true;
                    break;
                }
                for (size_t vi : output_inputs) {
                    if (contributes(hi, vi)) {
                        mutate_old = true;
                        break;
                    }
                }
            }

            const uint32_t run_output_begin = dst_entry;
            if (!refresh_stable) {
                // Preserve ordinary insertion's exact newest-first packed
                // order; survivor routes follow these prepended newcomers.
                for (size_t hi = request_end; hi > request_begin; --hi) {
                    const size_t index = hi - 1;
                    if (action(index) != 0) continue;
                    uint64_t request_chunk = 0, request_la = 0;
                    uint32_t request_slot = 0;
                    route(hashes[index], &request_chunk, &request_slot, &request_la);
                    emit(insert_width == 0 ? 0 : request_la >> (la_bits - insert_width), output_local);
                }
            }
            if (occupied && !mutate_old) {
                copy_old_runs(1, slot_bit);
            } else if (occupied) {
                bool run_done = false;
                while (!run_done) {
                    if (src_entry >= old_count) {
                        LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
                            axiom::DiagnosticPrintf(log,
                                         "[trlmap] FATAL fused route underrun "
                                         "chunk=%llu slot=%u old=%u\n",
                                         static_cast<unsigned long long>(group_chunk),
                                         slot_bit, old_count);
                        });
                        std::abort();
                    }
                    const size_t src_bit =
                        static_cast<size_t>(src_entry) * bpe;
                    run_done = UnpackBits(src, src_bit, 1) != 0;
                    const uint64_t entry_la = la_bits == 0
                        ? 0 : UnpackBits(src, src_bit + 1, la_bits);
                    const uint64_t value_local =
                        UnpackBits(src, src_bit + 1 + la_bits, value_bits);
                    const uint16_t entry_value = static_cast<uint16_t>(
                        st.cfg.valueMin + value_local);
                    ++src_entry;

                    bool refresh = false;
                    if (refresh_stable && entry_value == output_value) {
                        for (size_t hi = request_begin;
                             hi < request_end; ++hi) {
                            if (action(hi) != 1) continue;
                            uint64_t request_chunk = 0;
                            uint32_t request_slot = 0;
                            uint64_t request_la = 0;
                            route(hashes[hi], &request_chunk, &request_slot,
                                  &request_la);
                            const uint64_t old_prefix = old_width == 0
                                ? 0 : request_la >> (la_bits - old_width);
                            if (entry_la != old_prefix) continue;
                            retained_actions[hi] = 2;
                            refresh = true;
                            break;
                        }
                    }

                    bool drop = false;
                    if (!refresh) {
                        if (value_local >= st.value_widths.size()) std::abort();
                        for (size_t hi = request_begin;
                             hi < request_end && !drop; ++hi) {
                            uint64_t request_chunk = 0;
                            uint32_t request_slot = 0;
                            uint64_t request_la = 0;
                            route(hashes[hi], &request_chunk, &request_slot,
                                  &request_la);
                            for (size_t vi : output_inputs) {
                                if (values[vi] != entry_value ||
                                    !contributes(hi, vi)) {
                                    continue;
                                }
                                // Provenance names one source generation:
                                // an epoch member's old prefix, or an unrelated
                                // value's exact registry encoding.
                                const uint8_t width = sources[vi].width;
                                const bool matches_source = entry_la ==
                                    (width == 0 ? 0 : request_la >> (la_bits - width));
                                if (!matches_source) {
                                    continue;
                                }
                                consume(hi, vi);
                                drop = true;
                                break;
                            }
                        }
                    }
                    if (refresh || drop) {
                        drops += drop ? 1u : 0u;
                        continue;
                    }
                    emit(entry_la, value_local);
                }
            }

            bool appended = false;
            for (size_t hi = request_begin; refresh_stable && hi < request_end; ++hi) {
                if (action(hi) != 0) continue;
                if (!appended && dst_entry != run_output_begin) {
                    PackBits(dst,
                             static_cast<size_t>(dst_entry - 1) * bpe,
                             0, 1);
                }
                uint64_t request_chunk = 0;
                uint32_t request_slot = 0;
                uint64_t request_la = 0;
                route(hashes[hi], &request_chunk, &request_slot, &request_la);
                emit(request_la, output_local);
                appended = true;
            }
            for (size_t hi = request_begin; hi < request_end; ++hi) {
                if (action(hi) != 2) continue;
                if (!appended && dst_entry != run_output_begin) {
                    PackBits(dst,
                             static_cast<size_t>(dst_entry - 1) * bpe,
                             0, 1);
                }
                uint64_t request_chunk = 0;
                uint32_t request_slot = 0;
                uint64_t request_la = 0;
                route(hashes[hi], &request_chunk, &request_slot, &request_la);
                emit(request_la, output_local);
                retained_actions[hi] = 3;
                appended = true;
            }

            if (dst_entry != run_output_begin) {
                PackBits(dst, static_cast<size_t>(dst_entry - 1) * bpe, 1, 1);
                chunk.bitmap[slot_bit / 8] |=
                    static_cast<uint8_t>(1u << (slot_bit % 8));
            } else {
                chunk.bitmap[slot_bit / 8] &=
                    static_cast<uint8_t>(~(1u << (slot_bit % 8)));
            }
            old_slot_cursor = slot_bit + 1u;
        }

        // No later request can change the resident suffix. Its exact packed
        // extent is known, so carry it verbatim; post-validation proves its
        // unchanged bitmap/runend correspondence.
        if (src_entry < old_count) {
            const uint32_t tail_count = old_count - src_entry;
            if (dst_entry > allocation_count || tail_count > allocation_count - dst_entry) std::abort();
            CopyBitsAcross(
                dst, static_cast<size_t>(dst_entry) * bpe,
                src, static_cast<size_t>(src_entry) * bpe,
                static_cast<size_t>(tail_count) * bpe);
            src_entry = old_count;
            dst_entry += tail_count;
        }

        const size_t used_bits = static_cast<size_t>(dst_entry) * bpe;
        const size_t read_bytes = CalculateAllocationSize(dst_entry, bpe);
        const size_t used_bytes = (used_bits + 7) / 8;
        if ((used_bits & 7) != 0) {
            dst[used_bits >> 3] &= static_cast<uint8_t>(
                (1u << (used_bits & 7)) - 1u);
        }
        if (read_bytes > used_bytes)
            std::memset(dst + used_bytes, 0, read_bytes - used_bytes);

        if (src != nullptr) ReleaseEntries(chunk.entries_handle);
        ReleaseEntries(new_handle);
        if (src_entry != old_count || request_pos != group_end ||
            dst_entry + drops != upper_count) {
            LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
                axiom::DiagnosticPrintf(log,
                             "[trlmap] FATAL fused destination conservation "
                             "chunk=%llu old=%u read=%u add=%zu emitted=%u "
                             "drops=%llu stream=%zu/%zu\n",
                             static_cast<unsigned long long>(group_chunk),
                             old_count, src_entry, group_inserts, dst_entry,
                             static_cast<unsigned long long>(drops), request_pos,
                             group_end);
            });
            std::abort();
        }
        const uint64_t old_handle = chunk.entries_handle;
        TrlStoreEntriesHandle(chunk, new_handle);
        TrlChunkSetEntriesCapacity(chunk, new_heap);
        TrlStoreElementCount(chunk, dst_entry);
        if (old_handle != 0) TrlEntriesFree(old_handle);
        if (exact_result && (drops != group_sources || dst_entry != allocation_count)) std::abort();
        if (drops != 0 && !exact_result) MaybeShrinkChunkEntries(chunk, bpe, true);
        if (lock_stats != nullptr) {
            lock_stats->resident_entries_read += old_count;
            lock_stats->result_entries_written += dst_entry;
            lock_stats->allocated_bytes += new_heap;
        }
        if (!ValidateChunkLocked(chunk, bpe, "published-fused-post",
                                 group_chunk, diagnostics_.context())) {
            std::abort();
        }
        unlock_chunk();

        if (level_packed_entry_counts_ &&
            output_level < level_packed_entry_counts_len_) {
            if (group_inserts != 0) {
                level_packed_entry_counts_[output_level].fetch_add(
                    group_inserts, std::memory_order_relaxed);
            }
            if (drops != 0) {
                level_packed_entry_counts_[output_level].fetch_sub(
                    drops, std::memory_order_relaxed);
            }
        }
        if (inserted > UINT64_MAX - group_inserts ||
            level_drops > UINT64_MAX - drops) {
            std::abort();
        }
        inserted += group_inserts;
        level_drops += drops;
        group_begin = group_end;
    }

    if (inserted != insert_count ||
        (all_sources_in_main && level_drops != total_sources)) {
        LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
            axiom::DiagnosticPrintf(log,
                         "[trlmap] FATAL fused destination totals "
                         "inserted=%llu/%zu dropped=%llu/%llu\n",
                         static_cast<unsigned long long>(inserted), insert_count,
                         static_cast<unsigned long long>(level_drops),
                         static_cast<unsigned long long>(total_sources));
        });
        std::abort();
    }
    for (size_t hi = 0; hi < n; ++hi) {
        if (action(hi) != 0 && action(hi) != 3) {
            LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
                axiom::DiagnosticPrintf(log,
                             "[trlmap] FATAL unconsumed fused refresh hash=%llu "
                             "state=%u\n",
                             static_cast<unsigned long long>(hashes[hi]),
                             static_cast<unsigned>(action(hi)));
            });
            std::abort();
        }
        for (size_t vi : output_inputs) {
            if (!contributes(hi, vi)) {
                continue;
            }
            if (all_sources_in_main) {
                LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
                    axiom::DiagnosticPrintf(log,
                                 "[trlmap] FATAL unconsumed fused provenance "
                                 "hash=%llu input=%zu value=%u\n",
                                 static_cast<unsigned long long>(hashes[hi]), vi,
                                 static_cast<unsigned>(values[vi]));
                });
                std::abort();
            }
            consume(hi, vi);
        }
    }
    for (size_t vi : output_inputs) {
        const uint64_t removed = source_counts[vi];
        if (removed == 0) continue;
        const uint16_t value = values[vi];
        if (value >= kTrlMaxValueId) continue;
        const uint64_t old = value_entries_[value].fetch_sub(
            removed, std::memory_order_relaxed);
        if (old < removed) {
            LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
                axiom::DiagnosticPrintf(log,
                             "[trlmap] FATAL fused value-entry underflow value=%u "
                             "old=%llu remove=%llu\n",
                             static_cast<unsigned>(value),
                             static_cast<unsigned long long>(old),
                             static_cast<unsigned long long>(removed));
            });
            std::abort();
        }
    }
    return total_sources;
}

uint64_t TRLMap::MutatePublishedRoutesBySortedProvenanceWidthFrozen(
    const uint64_t* hashes, uint8_t* masks, size_t n,
    size_t mask_bytes, const std::vector<uint16_t>& values,
    uint16_t output_value, uint8_t* retained_actions,
    bool refresh_stable, bool skip_output_level,
    PublishedChunkLockStats* lock_stats) {
    if (n == 0 || values.empty()) return 0;
    if (hashes == nullptr || masks == nullptr ||
        mask_bytes < (values.size() + 7u) / 8u ||
        mask_bytes > (values.size() + 8u) / 8u ||
        (refresh_stable && retained_actions == nullptr)) {
        LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
            axiom::DiagnosticPrintf(log,
                         "[trlmap] FATAL invalid direct published-route mutation\n");
        });
        std::abort();
    }
#ifndef NDEBUG
    if (!std::is_sorted(hashes, hashes + n)) {
        LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
            axiom::DiagnosticPrintf(log,
                         "[trlmap] FATAL unsorted direct published-route stream\n");
        });
        std::abort();
    }
#endif

    auto contributes = [&](size_t hash_index, size_t value_index) {
        return (masks[hash_index * mask_bytes + value_index / 8u] &
                static_cast<uint8_t>(1u << (value_index % 8u))) != 0;
    };
    auto consume = [&](size_t hash_index, size_t value_index) {
        masks[hash_index * mask_bytes + value_index / 8u] &=
            static_cast<uint8_t>(~(1u << (value_index % 8u)));
    };

    RcuReadGuard rcu;
    const Layout& lay = *rcu_dereference(layout_);
    // Ordinary geometry changes still exclude the paired mutation.  A
    // stable-bottom lazy widen is different: the shared freeze pins the
    // migration snapshot while this task claims only the old parents named by
    // its hashes and then mutates their successor children.
    if (HasEagerMigrations(lay)) {
        LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
            axiom::DiagnosticPrintf(log,
                         "[trlmap] FATAL direct published-route mutation saw migration\n");
        });
        std::abort();
    }

    std::vector<PublishedSourceEncoding> sources(values.size());
    for (size_t vi = 0; vi < values.size(); ++vi) {
        const uint32_t level = LevelForValue(lay.levels, values[vi]);
        if (level >= kTrlMaxLevels) std::abort();
        sources[vi].level = static_cast<uint16_t>(level);
    }
    const uint32_t output_level = LevelForValue(lay.levels, output_value);
    std::vector<size_t> source_counts(values.size(), 0);
    std::array<size_t, kTrlMaxLevels> level_source_counts{};
    std::vector<size_t> level_inputs;
    level_inputs.reserve(values.size());
    const bool all_sources_in_main =
        delta_entries_.load(std::memory_order_relaxed) == 0;
    uint64_t total_sources = 0;

    // Count the packed provenance stream once. The old level loop tested all
    // input positions for every output once per physical source level; this
    // set-bit walk scales with actual contributors and supplies both exact
    // per-value accounting and each level's conservation target.
    for (size_t hi = 0; hi < n; ++hi) {
        for (size_t byte = 0; byte < mask_bytes; ++byte) {
            uint8_t remaining = masks[hi * mask_bytes + byte];
            while (remaining != 0) {
                const unsigned bit = static_cast<unsigned>(
                    __builtin_ctz(static_cast<unsigned>(remaining)));
                remaining = static_cast<uint8_t>(remaining & (remaining - 1));
                const size_t vi = byte * 8u + bit;
                if (vi >= values.size()) {
                    LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
                        axiom::DiagnosticPrintf(log,
                                     "[trlmap] FATAL provenance padding bit set "
                                     "hash=%llu input=%zu\n",
                                     static_cast<unsigned long long>(hashes[hi]), vi);
                    });
                    std::abort();
                }
                const uint32_t li = sources[vi].level;
                if (li >= level_source_counts.size() ||
                    source_counts[vi] == SIZE_MAX ||
                    level_source_counts[li] == SIZE_MAX) {
                    std::abort();
                }
                ++source_counts[vi];
                ++level_source_counts[li];
            }
        }
    }

    // One machine word covers the common multi-tier merge's source positions.
    // Keep the existing arbitrary-width path when the source set is wider.
    // The optional discard flag is not a source position: classification has
    // already cleared it, and it may add a stride byte at a word boundary.
    const bool word_level_projection = values.size() <= sizeof(uint64_t) * 8u;
    const uint32_t source_mask_bits = word_level_projection
        ? static_cast<uint32_t>(values.size()) : 0;
    for (uint32_t li = 0; li < lay.levels.size(); ++li) {
        if (skip_output_level && li == output_level) continue;
        level_inputs.clear();
        uint64_t word_level_inputs = 0;
        for (size_t vi = 0; vi < sources.size(); ++vi) {
            if (sources[vi].level == li) {
                level_inputs.push_back(vi);
                if (word_level_projection)
                    word_level_inputs |= UINT64_C(1) << vi;
            }
        }
        const uint8_t byte_level_inputs = static_cast<uint8_t>(word_level_inputs);
        const bool has_value = !level_inputs.empty();
        const bool refresh_here = refresh_stable && output_level == li;
        if (!has_value && !refresh_here) continue;

        const size_t level_source_count = level_source_counts[li];
        auto word_contributors_to_level = [&](size_t hi) {
            // The existing bounded loader reads exactly ceil(bits/8) bytes,
            // including an unaligned final record. It has a portable fallback.
            return detail::LoadPackedRouteWord(masks + hi * mask_bytes,
                                               0, source_mask_bits) & word_level_inputs;
        };
        auto hash_contributes_to_level = [&](size_t hi) {
            // Retain every physical input position, including repeated values.
            // Project once per level rather than decoding each source bit at
            // every chunk/slot boundary. Preserve the direct one-byte path.
            if (mask_bytes == 1)
                return (masks[hi] & byte_level_inputs) != 0;
            if (word_level_projection)
                return word_contributors_to_level(hi) != 0;
            for (size_t byte = 0; byte < mask_bytes; ++byte) {
                uint8_t remaining = masks[hi * mask_bytes + byte];
                while (remaining != 0) {
                    const unsigned bit = static_cast<unsigned>(
                        __builtin_ctz(static_cast<unsigned>(remaining)));
                    remaining = static_cast<uint8_t>(
                        remaining & (remaining - 1));
                    const size_t vi = byte * 8u + bit;
                    if (vi < sources.size() && sources[vi].level == li)
                        return true;
                }
            }
            return false;
        };

        bool has_refresh = false;
        if (refresh_here) {
            for (size_t hi = 0; hi < n; ++hi)
                has_refresh = has_refresh || retained_actions[hi] == 1;
        }
        if (level_source_count == 0 && !has_refresh) continue;

        // Compaction bypasses the exact insert delta. Preserve the embedder
        // contract when it is enabled, but materialize at most one compact
        // hash vector and never a record per contributor.
        if (!all_sources_in_main) {
            std::vector<uint64_t> delta_hashes;
            for (size_t vi : level_inputs) {
                if (source_counts[vi] == 0) continue;
                delta_hashes.clear();
                delta_hashes.reserve(source_counts[vi]);
                for (size_t hi = 0; hi < n; ++hi)
                    if (contributes(hi, vi)) delta_hashes.push_back(hashes[hi]);
                const std::vector<uint16_t> one_value{values[vi]};
                DeltaRemoveValues(delta_hashes.data(), delta_hashes.size(),
                                  one_value);
            }
        }

        const bool use_staging =
            MigrationForLevel(lay, li) != nullptr && MigrationForLevel(lay, li)->lazy_regeneration_widen &&
            MigrationForLevel(lay, li)->modified_level == li;
        if (use_staging) {
            PrepareLazyWidenParentsForHashesWidthFrozen(
                lay, li, hashes, n);
        }
        const LevelState& st = use_staging
            ? MigrationForLevel(lay, li)->staging_levels[li] : lay.levels[li];
        const uint8_t la_bits = st.cfg.lookaheadBits;
        const uint8_t value_bits = st.cfg.valueBits;
        const uint32_t bpe = st.bitsPerEntry;
        const uint8_t old_width = st.cfg.alt_width;
        const detail::PackedRouteRunCopyLayout run_copy_layout(bpe);
        // Eight source positions by eight local values fit in one scalar.
        // Each byte retains EVERY physical contributor of that logical value,
        // including repeated IDs. This is local computation, not a new map
        // table, per-route allocation, or persistent/transient representation.
        const bool byte_value_projection = mask_bytes == 1 &&
            static_cast<uint32_t>(st.cfg.valueMax - st.cfg.valueMin) < 8;
        uint64_t byte_value_inputs = 0;
        std::array<uint8_t, 8> byte_value_widths{};
        for (size_t vi : level_inputs) {
            sources[vi].width = PublishedSourceWidth(st, values[vi], diagnostics_.context());
            if (byte_value_projection) {
                const uint32_t local = values[vi] - st.cfg.valueMin;
                if (local >= 8) std::abort();
                byte_value_inputs |= UINT64_C(1) << (8u * local + vi);
                byte_value_widths[local] = sources[vi].width;
            }
        }
        if (refresh_here &&
            (!st.cfg.RefreshesValue(output_value) || old_width > la_bits)) {
            LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
                axiom::DiagnosticPrintf(log,
                             "[trlmap] FATAL direct refresh lacks a valid width epoch "
                             "level=%u old=%u full=%u\n",
                             li, static_cast<unsigned>(old_width),
                             static_cast<unsigned>(la_bits));
            });
            std::abort();
        }

        auto route = [&](uint64_t hash, uint64_t* chunk_idx,
                         uint32_t* slot_bit, uint64_t* lookahead) {
            const uint64_t local = st.cfg.bitSpacePower == 0
                ? 0 : hash >> (64 - st.cfg.bitSpacePower);
            const uint64_t slot = st.baseSlot + local;
            *chunk_idx = TrlSlotChunkIndex(slot);
            *slot_bit = static_cast<uint32_t>(
                TrlSlotBitOffsetInChunk(slot));
            if (lookahead != nullptr) {
                *lookahead = ExtractLookahead(
                    hash, st.cfg.bitSpacePower, la_bits,
                    lookaheadConsumed_);
            }
        };

        uint64_t level_drops = 0;
        size_t group_begin = 0;
        while (group_begin < n) {
            uint64_t group_chunk = 0;
            uint32_t ignored_slot = 0;
            route(hashes[group_begin], &group_chunk, &ignored_slot, nullptr);
            size_t group_end = group_begin;
            size_t group_sources = 0;
            bool group_has_refresh = false;
            while (group_end < n) {
                uint64_t next_chunk = 0;
                route(hashes[group_end], &next_chunk, &ignored_slot, nullptr);
                if (next_chunk != group_chunk) break;
                // Count exact contributors during boundary discovery, not
                // by decoding the resident payload a second time. Duplicate
                // logical values remain separate physical source positions.
                if (mask_bytes == 1) {
                    group_sources += static_cast<unsigned>(__builtin_popcount(
                        static_cast<unsigned>(masks[group_end] & byte_level_inputs)));
                } else if (word_level_projection) {
                    group_sources += static_cast<unsigned>(__builtin_popcountll(
                        word_contributors_to_level(group_end)));
                } else {
                    for (size_t vi : level_inputs)
                        group_sources += contributes(group_end, vi);
                }
                group_has_refresh = group_has_refresh ||
                    (refresh_here && retained_actions[group_end] == 1);
                ++group_end;
            }

            if (group_sources == 0 && !group_has_refresh) {
                group_begin = group_end;
                continue;
            }

            LockLevelChunkProfiled(st, group_chunk, lock_stats);
            const auto chunk_lock_acquired = std::chrono::steady_clock::now();
            auto unlock_chunk = [&] {
                if (lock_stats != nullptr) {
                    lock_stats->hold_ns += static_cast<uint64_t>(
                        std::chrono::duration_cast<std::chrono::nanoseconds>(
                            std::chrono::steady_clock::now() -
                            chunk_lock_acquired).count());
                }
                UnlockLevelChunk(st, group_chunk);
            };
            Chunk* loaded_chunk = LoadLevelChunk(st, group_chunk);
            if (loaded_chunk == nullptr) {
                unlock_chunk();
                group_begin = group_end;
                continue;
            }
            Chunk& chunk = *loaded_chunk;
            if (chunk.elementCount == 0 || chunk.entries_handle == 0) {
                unlock_chunk();
                group_begin = group_end;
                continue;
            }
            if (!ValidateChunkLocked(chunk, bpe, "published-direct-pre",
                                     group_chunk, diagnostics_.context())) {
                std::abort();
            }

            const uint32_t old_count = chunk.elementCount;
            // Exact provenance fixes the result count before scanning. Keep
            // the same final class, but avoid compact-then-realloc's second
            // survivor copy. The replacement overlap is <= the old payload,
            // already charged by PublishedRelocationMapTransientUpperBound.
            // Delta/refresh/wide layouts retain the original mutation path.
            const bool exact_size_known = all_sources_in_main && !refresh_here &&
                run_copy_layout.supported() && !TrlShrinkEntriesDisabled();
            uint32_t expected_count = old_count;
            size_t result_heap = 0;
            bool stream_shrink = false;
            bool same_class = false;
            TrlEntriesHandle replacement_handle = 0;
            uint8_t* replacement = nullptr;
            if (exact_size_known) {
                if (group_sources > old_count) {
                    LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
                        axiom::DiagnosticPrintf(log,
                            "[trlmap] FATAL source chunk provenance exceeds population "
                            "chunk=%llu old=%u sources=%zu\n",
                            static_cast<unsigned long long>(group_chunk),
                            old_count, group_sources);
                    });
                    std::abort();
                }
                expected_count = old_count - static_cast<uint32_t>(group_sources);
                if (expected_count == 0) {
                    // Still consume and verify every old witness below.
                    stream_shrink = true;
                } else {
                    result_heap = HeapAllocationSize(expected_count, bpe);
                    const size_t result_class = TrlEntriesRequestBlockSize(result_heap);
                    const size_t old_capacity = TrlChunkEntriesCapacity(chunk);
                    same_class = result_class == old_capacity;
                    if (same_class && lock_stats != nullptr) {
                        ++lock_stats->inplace_chunks;
                        // MaybeShrink only calls realloc for needed < capacity.
                        // Rinne's non-packed Reallocate does not itself skip
                        // allocation/copy when both requests map to one class.
                        if (result_heap < old_capacity)
                            lock_stats->inplace_allocation_bytes_avoided += result_heap;
                    } else if (result_class < old_capacity) {
                        replacement_handle = TrlEntriesAlloc(result_heap);
                        if (replacement_handle != 0) {
                            replacement = PinEntries(replacement_handle);
                            stream_shrink = true;
                            if (lock_stats != nullptr) {
                                lock_stats->allocated_bytes += result_heap;
                                ++lock_stats->stream_chunks;
                            }
                        }
                        // Allocation failure retains the original in-place
                        // mutation and best-effort shrink, including its
                        // valid old-buffer fallback.
                    }
                }
            }
            const TrlEntriesHandle old_handle = chunk.entries_handle;
            uint8_t* arr = PinEntries(old_handle);
            detail::PackedRouteStreamWriter<> output(replacement);
            uint64_t written_entries = 0;
            uint32_t src_entry = 0;
            uint32_t dst_entry = 0;
            uint64_t drops = 0;
            size_t request_pos = group_begin;

            // Untouched source intervals are bit-identical. Count their runs
            // from bitmap words, advance over runends, and shift each entire
            // interval once. The cursor never revisits a bitmap bit modified
            // by an earlier requested slot. Same-class/fallback paths shift
            // left in place; a real shrink streams directly to its final class.
            uint32_t old_slot_cursor = 0;
            auto old_runs_before = [&](uint32_t end_slot) {
                uint32_t runs = 0;
                uint32_t slot = old_slot_cursor;
                while (slot < end_slot) {
                    const uint32_t word_index = slot >> 6u;
                    uint64_t word = 0;
                    std::memcpy(&word, &chunk.bitmap[word_index * 8u], sizeof(word));
                    word &= ~UINT64_C(0) << (slot & 63u);
                    const uint32_t word_end = std::min(end_slot, (word_index + 1u) << 6u);
                    if ((word_end & 63u) != 0)
                        word &= (UINT64_C(1) << (word_end & 63u)) - 1u;
                    runs += static_cast<uint32_t>(__builtin_popcountll(word));
                    slot = word_end;
                }
                old_slot_cursor = end_slot;
                return runs;
            };
            auto copy_old_runs = [&](uint32_t runs) {
                if (runs == 0) return;
                const uint32_t begin = src_entry;
                uint32_t completed = 0;
                if (stream_shrink) {
                    // Bound output before any store, including malformed
                    // provenance that later fails the conservation check.
                    if (dst_entry > expected_count) std::abort();
                    const auto span = detail::CopyPackedRouteRunsToStream(
                        output, arr, static_cast<size_t>(src_entry) * bpe,
                        std::min(old_count - src_entry, expected_count - dst_entry),
                        runs, run_copy_layout);
                    src_entry += span.entries;
                    completed = span.runends;
                } else if (run_copy_layout.supported()) {
                    const auto span = detail::CopyPackedRouteRuns(
                        arr, static_cast<size_t>(dst_entry) * bpe,
                        arr, static_cast<size_t>(src_entry) * bpe,
                        old_count - src_entry, runs, run_copy_layout);
                    src_entry += span.entries;
                    completed = span.runends;
                } else {
                    while (src_entry < old_count && completed < runs) {
                        const size_t bit = static_cast<size_t>(src_entry) * bpe;
                        completed += (arr[bit >> 3u] >> (bit & 7u)) & 1u;
                        ++src_entry;
                    }
                }
                if (completed != runs) std::abort();
                if (!run_copy_layout.supported() && dst_entry != begin)
                    ShiftBitsLeft(arr, static_cast<size_t>(begin) * bpe,
                                  static_cast<size_t>(dst_entry) * bpe,
                                  static_cast<size_t>(src_entry - begin) * bpe);
                if (stream_shrink || dst_entry != begin)
                    written_entries += src_entry - begin;
                dst_entry += src_entry - begin;
            };

            while (request_pos < group_end) {
                // A hash routed only to another physical level must not
                // split this level's otherwise contiguous untouched span.
                while (request_pos < group_end &&
                       !hash_contributes_to_level(request_pos) &&
                       !(refresh_here && retained_actions[request_pos] == 1))
                    ++request_pos;
                if (request_pos == group_end) break;
                uint64_t request_chunk = 0;
                uint32_t slot_bit = 0;
                route(hashes[request_pos], &request_chunk, &slot_bit, nullptr);
                copy_old_runs(old_runs_before(slot_bit));
                old_slot_cursor = slot_bit + 1u;
                const size_t request_begin = request_pos;
                while (request_pos < group_end) {
                    uint64_t request_chunk = 0;
                    uint32_t request_slot = 0;
                    route(hashes[request_pos], &request_chunk,
                          &request_slot, nullptr);
                    if (request_slot != slot_bit) break;
                    ++request_pos;
                }
                const size_t request_end = request_pos;

                const bool occupied =
                    ((chunk.bitmap[slot_bit / 8] >> (slot_bit % 8)) & 1u) != 0;
                if (!occupied) continue;

                bool slot_has_work = false;
                for (size_t hi = request_begin;
                     hi < request_end && !slot_has_work; ++hi) {
                    if (refresh_here && retained_actions[hi] == 1) {
                        slot_has_work = true;
                        break;
                    }
                    slot_has_work = hash_contributes_to_level(hi);
                }

                if (!slot_has_work) {
                    copy_old_runs(1);
                    continue;
                }

                uint32_t kept_in_run = 0;
                size_t last_kept_bit = 0;
                uint64_t pending_kept = 0;
                bool run_done = false;
                while (!run_done) {
                    if (src_entry >= old_count) {
                        LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
                            axiom::DiagnosticPrintf(log,
                                         "[trlmap] FATAL direct route stream underrun "
                                         "chunk=%llu slot=%u old=%u kept=%u\n",
                                         static_cast<unsigned long long>(group_chunk),
                                         slot_bit, old_count, kept_in_run);
                        });
                        std::abort();
                    }
                    const size_t src_bit =
                        static_cast<size_t>(src_entry) * bpe;
                    // Decode the packed entry once, not bit-by-bit once per
                    // field. Wider layouts retain separate bounded fields.
                    const uint64_t packed = bpe <= 64
                        ? (stream_shrink
                            ? detail::LoadPackedRouteWord(arr, src_bit, bpe)
                            : detail::LoadPackedRouteBits(arr, src_bit, bpe)) : 0;
                    run_done = bpe <= 64 ? (packed & 1u) != 0
                        : detail::LoadPackedRouteBits(arr, src_bit, 1) != 0;
                    const uint64_t entry_la = bpe <= 64
                        ? (packed >> 1u) & ((UINT64_C(1) << la_bits) - 1u)
                        : detail::LoadPackedRouteBits(arr, src_bit + 1, la_bits);
                    const uint64_t value_local = value_bits == 0 ? 0 : bpe <= 64
                        ? packed >> (1u + la_bits)
                        : detail::LoadPackedRouteBits(arr, src_bit + 1 + la_bits, value_bits);
                    const uint16_t value = static_cast<uint16_t>(
                        st.cfg.valueMin + value_local);
                    ++src_entry;

                    bool defer_refresh = false;
                    if (refresh_here && value == output_value) {
                        for (size_t hi = request_begin; hi < request_end; ++hi) {
                            if (retained_actions[hi] != 1) continue;
                            uint64_t request_chunk = 0;
                            uint32_t request_slot = 0;
                            uint64_t request_la = 0;
                            route(hashes[hi], &request_chunk, &request_slot,
                                  &request_la);
                            const uint64_t old_prefix = old_width == 0
                                ? 0 : request_la >> (la_bits - old_width);
                            if (entry_la != old_prefix) continue;
                            // Claimed entries are omitted here and emitted in
                            // full-width request order after the old run has
                            // been scanned, preserving [old][full] ordering.
                            retained_actions[hi] = 2;
                            defer_refresh = true;
                            break;
                        }
                    }

                    bool drop = false;
                    if (!defer_refresh) {
                        if (value_local >= st.value_widths.size()) std::abort();
                        const uint8_t byte_value_candidates = byte_value_projection && value_local < 8
                            ? static_cast<uint8_t>(byte_value_inputs >> (8u * value_local)) : 0;
                        for (size_t hi = request_begin;
                             hi < request_end && !drop; ++hi) {
                            if (byte_value_projection &&
                                (masks[hi] & byte_value_candidates) == 0)
                                continue;
                            uint64_t request_chunk = 0;
                            uint32_t request_slot = 0;
                            uint64_t request_la = 0;
                            route(hashes[hi], &request_chunk, &request_slot,
                                  &request_la);
                            if (byte_value_projection) {
                                const uint8_t width = byte_value_widths[value_local];
                                const bool matches_source = entry_la ==
                                    (width == 0 ? 0 : request_la >> (la_bits - width));
                                if (matches_source) {
                                    const unsigned candidates =
                                        masks[hi] & byte_value_candidates;
                                    // Preserve the original lowest-input-first
                                    // multiplicity rule and exact prefix test.
                                    consume(hi, static_cast<size_t>(
                                        __builtin_ctz(candidates)));
                                    drop = true;
                                }
                                continue;
                            }
                            for (size_t byte = 0;
                                 byte < mask_bytes && !drop; ++byte) {
                                uint8_t remaining =
                                    masks[hi * mask_bytes + byte];
                                while (remaining != 0) {
                                    const unsigned bit = static_cast<unsigned>(
                                        __builtin_ctz(static_cast<unsigned>(
                                            remaining)));
                                    remaining = static_cast<uint8_t>(
                                        remaining & (remaining - 1));
                                    const size_t vi = byte * 8u + bit;
                                    if (vi >= values.size() ||
                                        sources[vi].level != li ||
                                        values[vi] != value) {
                                        continue;
                                    }
                                    const uint8_t width = sources[vi].width;
                                    const bool matches_source = entry_la ==
                                        (width == 0 ? 0 : request_la >> (la_bits - width));
                                    if (!matches_source) {
                                        continue;
                                    }
                                    consume(hi, vi);
                                    drop = true;
                                    break;
                                }
                            }
                        }
                    }
                    if (defer_refresh || drop) {
                        drops += drop ? 1u : 0u;
                        continue;
                    }

                    const size_t dst_bit =
                        static_cast<size_t>(dst_entry) * bpe;
                    if (stream_shrink) {
                        if (dst_entry >= expected_count) std::abort();
                        // Keep one entry in a register until its successor is
                        // known. The final continuation is emitted once, not
                        // patched in the destination after the run is copied.
                        if (kept_in_run != 0) output.Append(pending_kept, bpe);
                        pending_kept = packed & ~UINT64_C(1);
                    } else if (bpe <= 64) {
                        detail::StorePackedRouteBits(arr, dst_bit, packed & ~UINT64_C(1), bpe);
                    } else {
                        detail::StorePackedRouteBits(arr, dst_bit, 0, 1);
                        detail::StorePackedRouteBits(arr, dst_bit + 1, entry_la, la_bits);
                        detail::StorePackedRouteBits(arr, dst_bit + 1 + la_bits,
                                                     value_local, value_bits);
                    }
                    last_kept_bit = dst_bit;
                    ++dst_entry;
                    ++kept_in_run;
                    ++written_entries;
                }

                if (refresh_here) {
                    const uint64_t output_local =
                        static_cast<uint64_t>(output_value - st.cfg.valueMin);
                    for (size_t hi = request_begin; hi < request_end; ++hi) {
                        if (retained_actions[hi] != 2) continue;
                        uint64_t request_chunk = 0;
                        uint32_t request_slot = 0;
                        uint64_t request_la = 0;
                        route(hashes[hi], &request_chunk, &request_slot,
                              &request_la);
                        const size_t dst_bit =
                            static_cast<size_t>(dst_entry) * bpe;
                        PackBits(arr, dst_bit, 0, 1);
                        if (la_bits != 0)
                            PackBits(arr, dst_bit + 1, request_la, la_bits);
                        PackBits(arr, dst_bit + 1 + la_bits,
                                 output_local, value_bits);
                        last_kept_bit = dst_bit;
                        ++dst_entry;
                        ++kept_in_run;
                        ++written_entries;
                        retained_actions[hi] = 3;
                    }
                }

                if (kept_in_run != 0) {
                    if (stream_shrink) output.Append(pending_kept | UINT64_C(1), bpe);
                    else arr[last_kept_bit / 8] |=
                            static_cast<uint8_t>(1u << (last_kept_bit % 8));
                } else {
                    chunk.bitmap[slot_bit / 8] &=
                        static_cast<uint8_t>(~(1u << (slot_bit % 8)));
                }
            }

            copy_old_runs(old_runs_before(kTrlSlotsPerChunk));
            if (src_entry != old_count || dst_entry + drops != old_count ||
                (exact_size_known && drops != group_sources)) {
                LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
                    axiom::DiagnosticPrintf(log,
                                 "[trlmap] FATAL direct route conservation failure "
                                 "chunk=%llu old=%u read=%u kept=%u drops=%llu\n",
                                 static_cast<unsigned long long>(group_chunk),
                                 old_count, src_entry, dst_entry,
                                 static_cast<unsigned long long>(drops));
                });
                std::abort();
            }
            if (stream_shrink) {
                // The original in-place compactor changes only occupied bits;
                // its rounded-four checkpoint/read padding keeps the original
                // bytes at the final end position. Preserve those exact bits
                // from the still-immutable source, without a destination RMW.
                const size_t used_bits = static_cast<size_t>(dst_entry) * bpe;
                const size_t read_bits = CalculateAllocationSize(dst_entry, bpe) * 8u;
                detail::AppendPackedRouteBits(output, arr, used_bits, read_bits - used_bits);
                output.Finish();
                ReleaseEntries(replacement_handle);
                TrlStoreEntriesHandle(chunk, replacement_handle);
                TrlChunkSetEntriesCapacity(chunk, result_heap);
            }
            TrlStoreElementCount(chunk, dst_entry);
            if (drops != 0 && level_packed_entry_counts_ &&
                li < level_packed_entry_counts_len_) {
                level_packed_entry_counts_[li].fetch_sub(
                    drops, std::memory_order_relaxed);
            }
            ReleaseEntries(old_handle);
            if (stream_shrink) {
                TrlEntriesFree(old_handle);
            } else if (drops != 0 && !same_class) {
                MaybeShrinkChunkEntries(chunk, bpe, true);
                if (chunk.entries_handle != 0 && chunk.entries_handle != old_handle) {
                    // Fallback realloc copies the compacted result once more.
                    written_entries += dst_entry;
                    if (lock_stats != nullptr) {
                        lock_stats->resident_entries_read += dst_entry;
                        lock_stats->allocated_bytes += HeapAllocationSize(dst_entry, bpe);
                    }
                }
            }
            if (lock_stats != nullptr) {
                lock_stats->resident_entries_read += old_count;
                lock_stats->result_entries_written += written_entries;
            }
            if (!ValidateChunkLocked(chunk, bpe, "published-direct-post",
                                     group_chunk, diagnostics_.context())) {
                std::abort();
            }
            unlock_chunk();
            if (drops > UINT64_MAX - level_drops) std::abort();
            level_drops += drops;
            group_begin = group_end;
        }

        if (all_sources_in_main && level_drops != level_source_count) {
            LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
                axiom::DiagnosticPrintf(log,
                             "[trlmap] FATAL direct route multiplicity mismatch "
                             "level=%u expected=%zu dropped=%llu\n",
                             li, level_source_count,
                             static_cast<unsigned long long>(level_drops));
            });
            std::abort();
        }
        for (size_t vi : level_inputs) {
            const uint64_t removed = source_counts[vi];
            if (removed == 0) continue;
            if (removed > UINT64_MAX - total_sources) std::abort();
            total_sources += removed;
            const uint16_t value = values[vi];
            if (value >= kTrlMaxValueId) continue;
            const uint64_t old = value_entries_[value].fetch_sub(
                removed, std::memory_order_relaxed);
            if (old < removed) {
                LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
                    axiom::DiagnosticPrintf(log,
                                 "[trlmap] FATAL value-entry underflow value=%u "
                                 "old=%llu remove=%llu\n",
                                 static_cast<unsigned>(value),
                                 static_cast<unsigned long long>(old),
                                 static_cast<unsigned long long>(removed));
                });
                std::abort();
            }
        }
    }

    if (all_sources_in_main) {
        for (size_t hi = 0; hi < n; ++hi) {
            for (size_t byte = 0; byte < mask_bytes; ++byte) {
                const uint8_t remaining = masks[hi * mask_bytes + byte];
                if (remaining == 0) continue;
                const size_t vi = byte * 8u +
                    static_cast<size_t>(__builtin_ctz(
                        static_cast<unsigned>(remaining)));
                LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
                    axiom::DiagnosticPrintf(log,
                                 "[trlmap] FATAL unconsumed direct provenance "
                                 "hash=%llu input=%zu value=%u\n",
                                 static_cast<unsigned long long>(hashes[hi]), vi,
                                 vi < values.size()
                                     ? static_cast<unsigned>(values[vi]) : 0u);
                });
                std::abort();
            }
        }
    }
    if (refresh_stable) {
        for (size_t hi = 0; hi < n; ++hi) {
            if (retained_actions[hi] == 0 || retained_actions[hi] == 3) continue;
            LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
                axiom::DiagnosticPrintf(log,
                             "[trlmap] FATAL unconsumed direct refresh hash=%llu "
                             "state=%u\n",
                             static_cast<unsigned long long>(hashes[hi]),
                             static_cast<unsigned>(retained_actions[hi]));
            });
            std::abort();
        }
    }
    return total_sources;
}

void TRLMap::RemoveRoutesByHashBatchesIncremental(
    std::vector<std::vector<uint64_t>>& hashes_by_value,
    const std::vector<uint16_t>& values) {
    if (hashes_by_value.size() != values.size()) {
        LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
            axiom::DiagnosticPrintf(log,
                         "[trlmap] FATAL provenance removal shape mismatch: hashes=%zu values=%zu\n",
                         hashes_by_value.size(), values.size());
        });
        std::abort();
    }
    if (values.empty()) return;

    // Sort compact hashes before adding the per-source consumed mask.
    // The fixed-scratch in-place radix avoids retaining another full hash
    // vector beside the already-accounted provenance vectors. Each physical
    // level below then performs an at-most-eight-way merge directly into final
    // item_less order.
    for (auto& hashes : hashes_by_value) {
        if (hashes.size() < 2) continue;
        SortPublishedRecordsInPlace(
            hashes.data(), nullptr, hashes.size(), 0);
    }

    RcuReadGuard rcu;
    const Layout& lay = *rcu_dereference(layout_);
    std::vector<uint32_t> levels;
    for (uint16_t value : values) {
        const uint32_t li = LevelForValue(lay.levels, value);
        if (std::find(levels.begin(), levels.end(), li) == levels.end())
            levels.push_back(li);
    }

    for (uint32_t li : levels) {
        std::vector<uint16_t> level_values;
        std::vector<size_t> source_indices;
        for (size_t i = 0; i < values.size(); ++i) {
            if (LevelForValue(lay.levels, values[i]) == li) {
                level_values.push_back(values[i]);
                source_indices.push_back(i);
            }
        }
        if (level_values.size() > 64) {
            LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
                axiom::DiagnosticPrintf(log,
                             "[trlmap] FATAL provenance removal has %zu values in level %u\n",
                             level_values.size(), li);
            });
            std::abort();
        }

        // Delta entries retain full hashes and values, so retire only the
        // value that actually contributed each output key.
        for (size_t vi = 0; vi < source_indices.size(); ++vi) {
            const auto& hashes = hashes_by_value[source_indices[vi]];
            const std::vector<uint16_t> one_value{level_values[vi]};
            DeltaRemoveValues(hashes.data(), hashes.size(), one_value);
        }

        const LevelState& st = lay.levels[li];
        RemoveBatchItems items;
        size_t total = 0;
        for (size_t si : source_indices) total += hashes_by_value[si].size();
        items.reserve(total);
        const uint64_t all_bits = level_values.size() == 64
            ? ~uint64_t{0}
            : ((uint64_t{1} << level_values.size()) - 1u);
        struct MergeHead {
            uint64_t hash;
            size_t value_index;
            size_t offset;
        };
        const auto head_greater = [](const MergeHead& a, const MergeHead& b) {
            if (a.hash != b.hash) return a.hash > b.hash;
            return a.value_index > b.value_index;
        };
        std::priority_queue<MergeHead, std::vector<MergeHead>,
                            decltype(head_greater)> heads(head_greater);
        for (size_t vi = 0; vi < source_indices.size(); ++vi) {
            const auto& hashes = hashes_by_value[source_indices[vi]];
            if (!hashes.empty()) heads.push({hashes[0], vi, 0});
        }
        while (!heads.empty()) {
            const MergeHead head = heads.top();
            heads.pop();
            const uint64_t hash = head.hash;
            // Bits for every non-contributing value start consumed. The dense
            // matcher can therefore remove only this key's source.
            items.push_back(RemoveBatchItem{
                hash, all_bits & ~(uint64_t{1} << head.value_index)});

            const auto& hashes = hashes_by_value[source_indices[head.value_index]];
            const size_t next = head.offset + 1;
            if (next < hashes.size())
                heads.push({hashes[next], head.value_index, next});
        }
        // Large exact-retirement batches are already in numeric hash order,
        // hence chunk order. Split only at chunk boundaries: each worker owns
        // disjoint packed chunks, so it performs the same one-repack-per-chunk
        // algorithm without lock contention or duplicate passes. Keep one
        // parallel retirement in flight globally; concurrent compactions and
        // flush insertion already provide their own parallelism.
        constexpr size_t kParallelRemoveMinItems = 1u << 15;
        static std::atomic<int> parallel_remove_inflight{0};
        bool take_parallel = false;
        if (ParallelExactRetirementEnabled(diagnostics_.context()) &&
            items.size() >= kParallelRemoveMinItems) {
            int expected = 0;
            take_parallel = parallel_remove_inflight.compare_exchange_strong(
                expected, 1, std::memory_order_acq_rel);
        }
        if (!take_parallel) {
            RemoveMatchingBatchFromLevel(lay, li, level_values, items,
                                         /*exact_shrink=*/true,
                                         /*refresh_full_width=*/false,
                                         /*range_begin=*/0,
                                         /*range_end=*/items.size(),
                                         /*presorted=*/true);
        } else {
            struct ParallelRemoveGuard {
                std::atomic<int>& inflight;
                ~ParallelRemoveGuard() {
                    inflight.store(0, std::memory_order_release);
                }
            } parallel_guard{parallel_remove_inflight};
            std::array<size_t, 5> cuts{0, 0, 0, 0, items.size()};
            const auto item_chunk = [&](const RemoveBatchItem& item) {
                const uint64_t local = st.cfg.bitSpacePower == 0
                    ? 0 : (item.hash >> (64 - st.cfg.bitSpacePower));
                return TrlSlotChunkIndex(st.baseSlot + local);
            };
            for (size_t q = 1; q < 4; ++q) {
                size_t cut = std::max(cuts[q - 1], items.size() * q / 4);
                while (cut < items.size() && cut > 0 &&
                       item_chunk(items[cut - 1]) == item_chunk(items[cut])) {
                    ++cut;
                }
                cuts[q] = cut;
            }
            std::vector<std::thread> workers;
            std::array<std::exception_ptr, 4> failures{};
            // The immutable map owner wins over an unrelated ambient owner.
            // Every accepted lane joins before its borrowed layout/items/job
            // leave this invocation, including a partial thread-start refusal.
            IoRetryContext* const retry_context = io_retry_owner_
                ? io_retry_owner_ : current_io_retry_context;
            IoRetryJob* const retry_job = retry_context == current_io_retry_context
                ? current_io_retry_job : nullptr;
            const auto run_lane = [&](size_t q) {
                IoRetryScope retry_scope(retry_context, retry_job);
                DiagnosticScope diagnostic_scope(diagnostics_.context());
                try {
                    RemoveMatchingBatchFromLevel(
                        lay, li, level_values, items,
                        /*exact_shrink=*/true,
                        /*refresh_full_width=*/false,
                        cuts[q], cuts[q + 1], /*presorted=*/true);
                } catch (const IoShutdownError& error) {
                    // Audited scalar fallback releases its exact chunk/pin
                    // before this boundary. Generic dense mutation failures
                    // retain their existing fatal contract.
                    if (retry_context) retry_context->BeginFailure(error.code().value());
                    failures[q] = std::current_exception();
                }
            };
            int start_error = 0;
            try {
                workers.reserve(3);
                for (size_t q = 1; q < 4; ++q) {
                    if (cuts[q] == cuts[q + 1]) continue;
                    workers.emplace_back(run_lane, q);
                }
            } catch (const std::system_error& error) {
                start_error = error.code().value();
            } catch (const std::bad_alloc&) {
                start_error = ENOMEM;
            }
            if (start_error && retry_context) retry_context->BeginFailure(start_error);
            if (!start_error && cuts[0] != cuts[1]) run_lane(0);
            for (auto& worker : workers) worker.join();
            if (start_error) {
                DiagnosticScope diagnostic_scope(diagnostics_.context());
                FailIoTerminal(start_error, "trl-remove-worker-start", retry_context);
            }
            for (const auto& failure : failures)
                if (failure) std::rethrow_exception(failure);
        }
        // Provenance batches contain exactly one source record per physical
        // route and disallow cross-value consumption above. Keep FC_NOW's
        // per-value population ledger on the same exact boundary as the
        // packed level count; leaving these counters untouched made empty
        // levels report millions of phantom entries and rendered the FPR-debt
        // telemetry unusable.
        for (size_t vi = 0; vi < source_indices.size(); ++vi) {
            const uint16_t value = level_values[vi];
            const uint64_t removed = hashes_by_value[source_indices[vi]].size();
            if (removed == 0 || value >= kTrlMaxValueId) continue;
            const uint64_t old = value_entries_[value].fetch_sub(
                removed, std::memory_order_relaxed);
            if (old < removed) {
                LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
                    axiom::DiagnosticPrintf(log,
                                 "[trlmap] FATAL value-entry underflow value=%u old=%llu remove=%llu\n",
                                 static_cast<unsigned>(value),
                                 static_cast<unsigned long long>(old),
                                 static_cast<unsigned long long>(removed));
                });
                std::abort();
            }
        }
    }
}

void TRLMap::RemoveRoutesByHashBatchSection(const uint64_t* hashes, size_t n,
                                            const std::vector<uint16_t>& values,
                                            bool exact_shrink) {
    RcuReadGuard rcu;
    const Layout& lay = *rcu_dereference(layout_);
    // Partition the shared value list by level, then route every hash once
    // per level holding any of its values (slot within a level depends only
    // on the hash). consumed_mask indexes the SHARED values vector, so a
    // value's bit means the same thing in every level pass.
    std::vector<uint32_t> levels_seen;
    if (values.size() > 64) {
        LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
            axiom::DiagnosticPrintf(log,
                         "[trlmap] FATAL RemoveRoutesByHashBatch: %zu remove-values "
                         "exceeds the 64-bit consumed mask\n", values.size());
        });
        std::abort();
    }
    for (size_t vi = 0; vi < values.size(); ++vi) {
        const uint32_t li = LevelForValue(lay.levels, values[vi]);
        bool seen = false;
        for (uint32_t s : levels_seen) {
            if (s == li) { seen = true; break; }
        }
        if (!seen) levels_seen.push_back(li);
    }
    RemoveBatchItems items;
    for (uint32_t li : levels_seen) {
        items.clear();
        items.reserve(n);
        for (size_t i = 0; i < n; ++i) {
            items.push_back(RemoveBatchItem{hashes[i], 0});
        }
        RemoveMatchingBatchFromLevel(lay, li, values, items, exact_shrink);
    }
}

void TRLMap::RemoveRoutesByHash(uint64_t hash, const std::vector<uint16_t>& values) {
    RcuReadGuard rcu;
    const Layout& lay = *rcu_dereference(layout_);
    std::unordered_map<uint32_t, std::unordered_map<uint16_t, int>> by_level;
    for (uint16_t v : values) {
        by_level[LevelForValue(lay.levels, v)][v]++;
    }
    for (auto& bl : by_level) {
        RemoveMatchingFromLevel(lay, bl.first, hash, bl.second);
    }
}

void TRLMap::CompactWithLayout(const Layout& lay, const uint8_t* key, size_t keyLen,
                               uint16_t new_value, const std::vector<uint16_t>& old_values,
                               const std::string& sstable_id) {
    CompactHashWithLayout(lay, HashKey(key, keyLen), new_value, old_values, sstable_id);
}

void TRLMap::CompactHashWithLayout(const Layout& lay, uint64_t hash,
                                   uint16_t new_value, const std::vector<uint16_t>& old_values,
                                   const std::string& sstable_id) {
    uint32_t levelIdx = 0;
    uint64_t localSlot = 0;
    uint64_t slot = GlobalSlotForHashAndValueWithLevels(hash, new_value, lay.levels, &levelIdx, &localSlot);
    const auto& st = lay.levels[levelIdx];
    const uint8_t bitSpacePower = st.cfg.bitSpacePower;
    const uint8_t lookaheadBits = st.cfg.lookaheadBits;
    const uint8_t valueBits = st.cfg.valueBits;
    const uint32_t bitsPerEntry = st.bitsPerEntry;
    const size_t maskVectorSize = st.continuationBitMask.size();

    if (new_value < st.cfg.valueMin || new_value > st.cfg.valueMax) {
        throw std::invalid_argument("TRLMap: Compact new_value out of routed level range");
    }
    const uint64_t lookahead = ExtractLookahead(hash, bitSpacePower, lookaheadBits, lookaheadConsumed_);

    uint64_t bitOffset = TrlSlotBitOffsetInChunk(slot);
    uint64_t chunkIdx = TrlSlotChunkIndex(slot);
    // Partition old values by level: same-level removals happen inside the
    // combined remove+insert repack below; cross-level removals run AFTER the
    // insert (insert-before-remove: a transient duplicate is benign — the DB
    // read path resolves candidate buckets by recency — a transient absence
    // would be a lost key).
    std::unordered_map<uint16_t, int> to_remove;
    std::unordered_map<uint32_t, std::unordered_map<uint16_t, int>> foreign_removals;
    for (uint16_t v : old_values) {
        const uint32_t vl = LevelForValue(lay.levels, v);
        if (vl == levelIdx) to_remove[v]++;
        else foreign_removals[vl][v]++;
    }
    // The in-run repack below inserts WITHOUT growing the buffer — valid only
    // when it also removes at least one same-level entry (net size <= old).
    // With no same-level removals (pure cross-level compaction) or an empty
    // destination chunk, insert via the general path, which allocates/grows.
    auto insert_then_foreign = [&]() {
        InsertFromHash(hash, new_value, /*appendToLog=*/false, sstable_id,
                       /*acquire_lock=*/true);
        for (auto& fr : foreign_removals) {
            RemoveMatchingFromLevel(lay, fr.first, hash, fr.second);
        }
    };
    if (to_remove.empty()) {
        insert_then_foreign();
        return;
    }
    LockLayoutChunk(lay, chunkIdx);
    // Redirect recheck (interleaving): if this chunk migrated to staging, the
    // combined in-place repack below (which assumes live-side cfg) does not
    // apply. Decompose onto the redirect-aware general paths, preserving the
    // insert-before-remove superset envelope: insert first, then same-level
    // removals, then foreign.
    if (MigrationTracks(lay, MigrationForLevel(lay, levelIdx), chunkIdx) &&
        MigrationAuthority(lay, MigrationForLevel(lay, levelIdx), chunkIdx) == 0) {
        UnlockLayoutChunk(lay, chunkIdx);
        InsertFromHash(hash, new_value, /*appendToLog=*/false, sstable_id,
                       /*acquire_lock=*/true);
        RemoveMatchingFromLevel(lay, levelIdx, hash, to_remove);
        for (auto& fr : foreign_removals) {
            RemoveMatchingFromLevel(lay, fr.first, hash, fr.second);
        }
        return;
    }
    Chunk* loaded_chunk = LoadLayoutChunk(lay, chunkIdx);
    if (loaded_chunk == nullptr) {
        UnlockLayoutChunk(lay, chunkIdx);   // detached slot
        insert_then_foreign();
        return;
    }
    Chunk& chunk = *loaded_chunk;
    uint8_t* targetArray = PinEntries(chunk.entries_handle);
    if (targetArray == nullptr) {
        UnlockLayoutChunk(lay, chunkIdx);
        insert_then_foreign();
        return;
    }
    uint32_t elementCount = chunk.elementCount;
    uint64_t endByte = bitOffset / 8;
    uint64_t endBitPos = bitOffset % 8;
    int slotCount = 0;
    for (uint64_t i = 0; i < endByte; i++)
        slotCount += PopCount8(chunk.bitmap[static_cast<size_t>(i)]);
    uint8_t lastByte = chunk.bitmap[static_cast<size_t>(endByte)];
    uint8_t lastByteStripped = (endBitPos == 0) ? 0 : (lastByte & ((1 << endBitPos) - 1));
    slotCount += PopCount8(lastByteStripped);
    uint32_t runStart = 0;
    uint32_t slotsCovered = 0;
    if (slotCount == 0) {
        runStart = 0;
    } else {
        size_t totalBits = static_cast<size_t>(elementCount) * bitsPerEntry;
        size_t numUint64Chunks = (totalBits + 63) / 64;
        uint32_t fastScanEntryIdx = 0;
        for (size_t fastChunkIdx = 0; fastChunkIdx < numUint64Chunks && slotsCovered < static_cast<uint32_t>(slotCount); fastChunkIdx++) {
            uint64_t dataWord = 0;
            size_t byteOffset = (fastChunkIdx * 64) / 8;
            size_t arraySizeBytes = CalculateAllocationSize(elementCount, bitsPerEntry);
            size_t bytesToRead = 8;
            if (byteOffset + bytesToRead > arraySizeBytes) bytesToRead = arraySizeBytes - byteOffset;
            for (size_t j = 0; j < bytesToRead && (byteOffset + j) < arraySizeBytes; j++) {
                dataWord |= (static_cast<uint64_t>(targetArray[byteOffset + j]) << (j * 8));
            }
            size_t maskIdx = fastChunkIdx % maskVectorSize;
            uint64_t mask = st.continuationBitMask[maskIdx];
            slotsCovered += static_cast<uint32_t>(__builtin_popcountll(dataWord & mask));
            fastScanEntryIdx = static_cast<uint32_t>((fastChunkIdx + 1) * 64 / bitsPerEntry);
            if (fastScanEntryIdx > elementCount) fastScanEntryIdx = elementCount;
        }
        uint32_t startBacktrack = (fastScanEntryIdx > (64 / bitsPerEntry)) ? (fastScanEntryIdx - static_cast<uint32_t>(64 / bitsPerEntry)) : 0;
        if (startBacktrack > elementCount) startBacktrack = elementCount;
        slotsCovered = 0;
        for (uint32_t i = 0; i < startBacktrack; i++) {
            size_t ebo = i * bitsPerEntry;
            if (((targetArray[ebo / 8] >> (ebo % 8)) & 1) == 1) slotsCovered++;
        }
        for (uint32_t i = startBacktrack; i < elementCount; i++) {
            size_t ebo = i * bitsPerEntry;
            uint8_t entryContinuation = (targetArray[ebo / 8] >> (ebo % 8)) & 1;
            if (entryContinuation == 1) {
                slotsCovered++;
                if (slotsCovered >= static_cast<uint32_t>(slotCount)) {
                    runStart = i + 1;
                    break;
                }
            }
            runStart = i + 1;
        }
    }
    uint32_t runEnd = runStart;
    for (uint32_t j = runStart; j < elementCount; j++) {
        size_t jEntryBitOffset = j * bitsPerEntry;
        uint8_t jContinuation = (targetArray[jEntryBitOffset / 8] >> (jEntryBitOffset % 8)) & 1;
        runEnd = j + 1;
        if (jContinuation == 1) break;
    }
    std::vector<uint32_t> indices_to_remove;
    for (uint32_t j = runStart; j < runEnd; j++) {
        size_t lookaheadBitOffset = j * bitsPerEntry + 1;
        uint64_t entryLookahead = UnpackBits(targetArray, lookaheadBitOffset, lookaheadBits);
        uint64_t entryValueLocal = UnpackBits(
            targetArray, lookaheadBitOffset + lookaheadBits, valueBits);
        // Match each candidate at ITS value's valid lookahead width (top-w
        // query bits; see LevelState::value_widths).
        const uint8_t w = st.value_widths[static_cast<size_t>(entryValueLocal)];
        if (!LaMatches(entryLookahead, lookahead, lookaheadBits, w, st.cfg.alt_width,
                       st.cfg.alt_width_active)) continue;
        uint64_t entryValue = static_cast<uint64_t>(st.cfg.valueMin) + entryValueLocal;
        uint16_t v = static_cast<uint16_t>(entryValue);
        auto it = to_remove.find(v);
        if (it != to_remove.end() && it->second > 0) {
            indices_to_remove.push_back(j);
            it->second--;
        }
    }
    const uint32_t K = static_cast<uint32_t>(indices_to_remove.size());
    if (K == 0) {
        // Nothing to reclaim in this run: the +1 repack would overrun the
        // buffer. Fall back to the general (allocating) insert path.
        ReleaseEntries(chunk.entries_handle);
        UnlockLayoutChunk(lay, chunkIdx);
        insert_then_foreign();
        return;
    }
    const uint32_t keptCount = (runEnd - runStart) - K;
    std::unordered_set<uint32_t> remove_set(indices_to_remove.begin(), indices_to_remove.end());

    // Copy kept entries to temp then back to [runStart, runStart+keptCount) so we don't overwrite.
    const size_t tempBytes = (keptCount * bitsPerEntry + 7) / 8;
    std::vector<uint8_t> temp(tempBytes);
    size_t tempBitOff = 0;
    for (uint32_t j = runStart; j < runEnd; j++) {
        if (remove_set.count(j)) continue;
        CopyBitsAcross(temp.data(), tempBitOff, targetArray,
                       static_cast<size_t>(j) * bitsPerEntry, bitsPerEntry);
        tempBitOff += bitsPerEntry;
    }
    for (uint32_t i = 0; i < keptCount; i++) {
        CopyBitsAcross(targetArray, static_cast<size_t>(runStart + i) * bitsPerEntry,
                       temp.data(), static_cast<size_t>(i) * bitsPerEntry, bitsPerEntry);
    }

    // Last kept entry is no longer the slot end; set its continuation bit to 0.
    if (keptCount > 0) {
        size_t lastKeptBit = (runStart + keptCount - 1) * bitsPerEntry;
        targetArray[lastKeptBit / 8] &= ~(1 << (lastKeptBit % 8));
    }

    // Shift tail [runEnd, elementCount) left by (K - 1) entries (net -K +1 for the new entry).
    const uint32_t newElementCount = elementCount - K + 1;
    const size_t tailBits = (elementCount - runEnd) * bitsPerEntry;
    const size_t dstBitOffset = (runStart + keptCount + 1) * bitsPerEntry;
    const size_t srcBitOffset = runEnd * bitsPerEntry;
    if (tailBits > 0)
        ShiftBitsLeft(targetArray, srcBitOffset, dstBitOffset, tailBits);

    // Pack new entry at runStart + keptCount: continuation=1, lookahead, value, consumed=0.
    const size_t entryBitOffset = (runStart + keptCount) * bitsPerEntry;
    size_t bitPos = 0;
    PackBits(targetArray, entryBitOffset + bitPos, 1, 1);  // continuation = 1 (slot end)
    bitPos += 1;
    {
        const uint64_t localValue =
            (new_value < st.cfg.valueMin) ? 0ULL : static_cast<uint64_t>(new_value - st.cfg.valueMin);
        // Store the new entry's lookahead at ITS value's valid width
        // (top-w bits of the full-width query lookahead, right-aligned).
        // CLAMPED like every other insert site (:4902, :6763): a registry
        // width above the field makes the shift count negative — UB, garbage
        // stored lookaheads (the documented 4f wreckage class).
        const uint8_t w_new = std::min<uint8_t>(
            st.value_widths[static_cast<size_t>(localValue)], st.cfg.lookaheadBits);
        PackBits(targetArray, entryBitOffset + bitPos, lookahead >> (lookaheadBits - w_new), lookaheadBits);
        bitPos += lookaheadBits;
        PackBits(targetArray, entryBitOffset + bitPos, localValue & ((valueBits >= 64) ? ~0ULL : ((1ULL << valueBits) - 1ULL)), valueBits);
    }
    bitPos += valueBits;

    TrlStoreElementCount(ChunkAt(lay, chunkIdx), newElementCount);

    if (level_packed_entry_counts_ && levelIdx < level_packed_entry_counts_len_) {
        const int64_t net = static_cast<int64_t>(1) - static_cast<int64_t>(K);
        if (net >= 0) {
            level_packed_entry_counts_[levelIdx].fetch_add(static_cast<uint64_t>(net),
                                                           std::memory_order_relaxed);
        } else {
            level_packed_entry_counts_[levelIdx].fetch_sub(static_cast<uint64_t>(-net),
                                                           std::memory_order_relaxed);
        }
    }

    ReleaseEntries(ChunkAt(lay, chunkIdx).entries_handle);
    MaybeShrinkChunkEntries(ChunkAt(lay, chunkIdx), bitsPerEntry);

    if (!sstable_id.empty())
        AppendToSstableSegment(lay, hash, sstable_id);

    UnlockLayoutChunk(lay, chunkIdx);

    // Phase 2: cross-level removals (one chunk lock at a time — never two).
    for (auto& fr : foreign_removals) {
        RemoveMatchingFromLevel(lay, fr.first, hash, fr.second);
    }
}

void TRLMap::AppendToSstableSegment(const Layout& lay, uint64_t hash, const std::string& sstable_id) {
    (void)lay;
    AppendHashesToSegment(&hash, 1, sstable_id);
}

void TRLMap::AppendHashesToSegment(const uint64_t* hashes, size_t n, const std::string& sstable_id) {
    if (sstable_id.empty() || n == 0) return;
    // TOP-bits prefix, not the full 64. Supersede-time removal decides membership
    // of a key in a prior run from these segments, and it decides it by routing
    // the hash: slot = hash >> (64 - bsp), then the lookahead field directly
    // below. Both live in the top K bits, and the level is chosen from the value,
    // so storing any width >= K leaves every decision bit-identical -- the bits
    // below K are never read by anything. Width is roundup8(K + 8) (see
    // trl_segment_hash_bits_ for why one spare byte is enough and why it is
    // monotone). Records stay self-describing via the leading width byte, so a
    // segment written before a K change is still readable after it.
    uint32_t num_bits = trl_segment_hash_bits_.load(std::memory_order_relaxed);
    if (num_bits == 0 || num_bits > 64) num_bits = 64;   // uninitialized -> full width
    const size_t payload_bytes = (num_bits + 7) / 8;     // num_bits is a multiple of 8
    SegmentShard& sh = SegmentShardFor(sstable_id);
    std::lock_guard<std::mutex> lock(sh.mu);
    auto [segment_it, inserted] = sh.map.try_emplace(
        sstable_id, MmapLargeAllocator<uint8_t>("axiom-trl-work"));
    (void)inserted;
    MmapLargeVector<uint8_t>& vec = segment_it->second;
    size_t prev = vec.size();
    vec.resize(prev + n * (1 + payload_bytes));
    uint8_t* out = vec.data() + prev;
    const uint32_t shift = 64u - num_bits;
    for (size_t k = 0; k < n; ++k) {
        const uint64_t h = (num_bits >= 64) ? hashes[k] : (hashes[k] >> shift);
        out[0] = static_cast<uint8_t>(num_bits);
        for (size_t i = 0; i < payload_bytes; ++i) {
            out[1 + i] = static_cast<uint8_t>(h >> (i * 8));
        }
        out += 1 + payload_bytes;
    }
}

void TRLMap::CheckSegmentHashWidth(uint32_t stored_bits) const {
    if (stored_bits == 0 || stored_bits >= 64) return;
    RcuReadGuard rcu;
    const Layout& lay = *rcu_dereference(layout_);
    uint32_t maxK = 0;
    for (const auto& st : lay.levels) {
        maxK = std::max(maxK, static_cast<uint32_t>(st.cfg.bitSpacePower) +
                                  static_cast<uint32_t>(st.cfg.lookaheadBits));
    }
    if (stored_bits >= maxK) return;
    const uint64_t seen = trl_narrow_segment_events_.fetch_add(1, std::memory_order_relaxed);
    if (seen < 16 || (seen & 0xFFFULL) == 0) {
        LogDiagnostic(axiom::LogLevel::Info, "routing", [&](std::ostream& log) {
            log << "[trlmap] WARNING: .trl segment carries " << stored_bits
                      << " hash bits but K is now " << maxK
                      << " -- removal matches on a shorter lookahead than the index stores,"
                         " widening the alias net past what the sweep's insert pass covered"
                         " (route loss possible). events=" << (seen + 1) << std::endl;
        });
    }
}

MmapLargeVector<uint8_t> TRLMap::TakeSstableSegment(const std::string& sstable_id) {
    SegmentShard& sh = SegmentShardFor(sstable_id);
    std::lock_guard<std::mutex> lock(sh.mu);
    auto it = sh.map.find(sstable_id);
    if (it == sh.map.end()) {
        return MmapLargeVector<uint8_t>();
    }
    MmapLargeVector<uint8_t> result = std::move(it->second);
    sh.map.erase(it);
    return result;
}

void TRLMap::InsertFromHash(uint64_t hash, uint16_t value, bool appendToLog,
                            const std::string& sstable_id, bool acquire_lock) {
    if (appendToLog) {
        insertions_since_checkpoint_.fetch_add(1, std::memory_order_relaxed);
    }

    // One read-side section + one snapshot for the whole insert. The snapshot
    // is immutable (only mig->old_chunk_valid elements flip, 1→0), so routing
    // needs no retry loop: route, lock, recheck once, insert.
    RcuReadGuard rcu;
    const Layout& lay = *rcu_dereference(layout_);

    uint32_t levelIdx = 0;
    uint64_t localSlot = 0;
    uint64_t slot = GlobalSlotForHashAndValueWithLevels(hash, value, lay.levels, &levelIdx, &localSlot);
    uint64_t chunkIdxOld = TrlSlotChunkIndex(slot);
    const MigrationState* mig = MigrationForLevel(lay, levelIdx);

    bool use_staging_chunk = MigrationTracks(lay, mig, chunkIdxOld) &&
                             MigrationAuthority(lay, mig, chunkIdxOld) == 0;

    ChunkReadLock chunk_lock;
    if (acquire_lock && !use_staging_chunk) {
        const auto& lock_level = lay.levels[LevelForChunkIdxStatic(lay.levels, chunkIdxOld)];
        chunk_lock.Lock(lock_level.storage->lock_bitmap, chunkIdxOld - lock_level.baseChunk);
        // The migration loop flips valid 1→0 under this same chunk lock;
        // recheck once now that we hold it. Monotonic, so no loop.
        if (MigrationTracks(lay, mig, chunkIdxOld) &&
            MigrationAuthority(lay, mig, chunkIdxOld) == 0) {
            chunk_lock.Reset();
            use_staging_chunk = true;
        }
    }
    if (use_staging_chunk) {
        slot = GlobalSlotForHashAndValueWithLevels(hash, value, mig->staging_levels, &levelIdx, &localSlot);
    }

    const auto& st = use_staging_chunk ? mig->staging_levels[levelIdx] : lay.levels[levelIdx];
    const uint8_t bitSpacePower = st.cfg.bitSpacePower;
    const uint8_t lookaheadBits = st.cfg.lookaheadBits;
    const uint8_t valueBits = st.cfg.valueBits;
    const uint32_t bitsPerEntry = st.bitsPerEntry;
    const size_t maskVectorSize = st.continuationBitMask.size();

    if (value < st.cfg.valueMin || value > st.cfg.valueMax) {
        throw std::invalid_argument("TRLMap: Put value out of routed level range");
    }
    const uint64_t lookahead = ExtractLookahead(hash, bitSpacePower, lookaheadBits, lookaheadConsumed_);

    uint64_t bitOffset = TrlSlotBitOffsetInChunk(slot);
    uint64_t chunkIdx = TrlSlotChunkIndex(slot);

    std::atomic<uint8_t>* lock_table = st.storage->lock_bitmap;
    const uint64_t physicalChunkIdx = chunkIdx - st.baseChunk;
    if (acquire_lock && use_staging_chunk) {
        chunk_lock.Lock(lock_table, physicalChunkIdx);
    }

    if (appendToLog) {
        AppendL0LogEntry(lay, hash, value);
    }
    if (!sstable_id.empty()) {
        AppendToSstableSegment(lay, hash, sstable_id);
    }

    Chunk** chunk_segs = st.storage->chunk_segs;

    Chunk* chunk_ptr = LoadChunkAt(chunk_segs, physicalChunkIdx);
    if (chunk_ptr == nullptr) {
        // Was: abort, on the 4e premise that activation precedes the first value. With
        // lazy segments a detached slot is reachable here by design, so materialise it.
        // A silent drop would be permanent route loss, so failure to attach still aborts.
        //
        // ATTACH INTO THE TABLE WE ARE ABOUT TO INDEX. This used to call EnsureSegment(lay,
        // ...) unconditionally, which attaches into the LIVE table -- correct only because
        // staging was eagerly allocated and so never null here. With a lazy staging table
        // that would leave chunk_segs[si] null and fault on the SegAt below.
        Chunk* attached = use_staging_chunk ? EnsureStagingSegment(*mig, chunkIdx)
                                            : EnsureSegment(lay, chunkIdx);
        if (attached == nullptr) {
            LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
                axiom::DiagnosticPrintf(log, "[trlmap] FATAL: cannot attach %s segment for chunk %llu\n",
                             use_staging_chunk ? "staging" : "live",
                             static_cast<unsigned long long>(chunkIdx));
            });
            std::abort();
        }
        chunk_ptr = &attached[physicalChunkIdx & (kChunksPerSeg - 1)];
    }
    Chunk& chunk = *chunk_ptr;
    const size_t bitOffsetInChunk = static_cast<size_t>(bitOffset);
    const size_t bitmapByte = bitOffsetInChunk / 8;
    const size_t bitmapBit = bitOffsetInChunk % 8;

    // Keep the old bitmap authoritative until allocation has succeeded and
    // the nonthrowing packed-byte commit is ready to begin.
    uint8_t continuationBit = static_cast<uint8_t>((chunk.bitmap[bitmapByte] >> bitmapBit) & 1U);
    
    // Entry format: [continuation_bit][lookahead_bits][value_bits]
    uint32_t* elementCount = &chunk.elementCount;

    // Get or allocate target array if null
    if (chunk.entries_handle == 0) {
        // Allocate initial capacity (4 slots); heap size from HeapAllocationSize(0, ...).
        size_t initialHeap = InitialChunkEntriesHeapSize(bitsPerEntry);
        TrlStoreEntriesHandle(chunk, TrlEntriesAlloc(initialHeap));
        if (chunk.entries_handle == 0) {
            DiagnosticScope diagnostic_scope(diagnostics_.context());
            FailIoTerminal(ENOMEM, "trl-insert-initial-allocation", io_retry_owner_);
        }
        {
            EntriesPin initial(chunk.entries_handle);
            std::memset(initial.ptr, 0, initialHeap);
        }
        TrlChunkSetEntriesCapacity(chunk, initialHeap);
        *elementCount = 0;
    }

    // Pin the entries buffer for the scan/shift window below. Released before
    // every exit; dropped and re-taken across the realloc, which changes both
    // the handle value and the backing address.
    std::optional<EntriesPin> entries_pin(std::in_place, chunk.entries_handle);
    uint8_t* base = entries_pin->ptr;

    // Count bits set to 1 in chunk-local bitmap up to bit offset
    // This tells us how many slots come before this slot
    uint64_t endByte = bitOffset / 8;
    uint64_t endBitPos = bitOffset % 8;
    
    // Count slots BEFORE the current slot
    // The current bit is excluded whether this is an existing run or a new slot.
    int slotCount = 0;
    
    // Count full bytes before the byte containing the current slot's bit
    for (uint64_t i = 0; i < endByte; i++) {
        slotCount += PopCount8(chunk.bitmap[static_cast<size_t>(i)]);
    }
    
    // Count bits in the last byte up to (but not including) endBitPos
    // This excludes the current slot's bit which is at endBitPos
    uint8_t lastByte = chunk.bitmap[static_cast<size_t>(endByte)];
    uint8_t lastByteStripped;
    if (endBitPos == 0) {
        // If endBitPos is 0, we're at the start of the byte, so count nothing from this byte
        // (the current slot's bit is at position 0, so we exclude the entire byte)
        lastByteStripped = 0;
    } else {
        // Mask to include bits 0 through (endBitPos-1) only, excluding bit endBitPos
        lastByteStripped = lastByte & ((1 << endBitPos) - 1);
    }
    slotCount += PopCount8(lastByteStripped);
    
    // std::cerr << "[DEBUG Put] slotCount=" << slotCount << " bitOffset=" << bitOffset << " endBitPos=" << endBitPos << " startByte=" << startByte << " endByte=" << endByte << std::endl;
    
    // Find insertion position using optimized mask-based scanning
    uint32_t insertPosition = 0;
    uint32_t slotsCovered = 0;
    uint32_t entriesForThisSlot = 0;
    
    if (*elementCount == 0) {
        // No entries, insert at position 0
        insertPosition = 0;
    } else if (slotCount == 0) {
        // Special case: slotCount == 0 means we're inserting into slot 0 (first slot)
        // Insert at position 0 (start of slot 0)
        insertPosition = 0;
        
        // Count how many entries already exist in slot 0 (to set continuation bits correctly)
        uint32_t j = 0;
        while (j < *elementCount) {
            size_t jEntryBitOffset = j * bitsPerEntry;
            size_t jByteIdx = jEntryBitOffset / 8;
            size_t jBitIdx = jEntryBitOffset % 8;
            uint8_t jContinuation = (base[jByteIdx] >> jBitIdx) & 1;
            entriesForThisSlot++;
            if (jContinuation == 1) {
                break;  // End of slot 0 sequence (slot boundary)
            }
            j++;
        }
    } else {
        // Fast scan using 64-bit mask operations
        size_t totalBits = static_cast<size_t>(*elementCount) * bitsPerEntry;
        size_t numUint64Chunks = (totalBits + 63) / 64;
        
        uint32_t fastScanEntryIdx = 0;
        
        // Fast scan: process 64-bit chunks until we've covered >= slotCount - 1 slots
        // for (size_t fastChunkIdx = 0; fastChunkIdx < numUint64Chunks && slotsCovered < static_cast<uint32_t>(slotCount - 1); fastChunkIdx++) {
        for (size_t fastChunkIdx = 0; fastChunkIdx < numUint64Chunks && slotsCovered < static_cast<uint32_t>(slotCount); fastChunkIdx++) {
            // Load 64 bits from entry data (may be unaligned)
            uint64_t dataWord = 0;
            size_t byteOffset = (fastChunkIdx * 64) / 8;
            
            // Read up to 8 bytes, but don't go past the end of the array
            size_t arraySizeBytes = CalculateAllocationSize(*elementCount, bitsPerEntry);
            size_t bytesToRead = 8;
            if (byteOffset + bytesToRead > arraySizeBytes) {
                bytesToRead = arraySizeBytes - byteOffset;
            }
            
            for (size_t j = 0; j < bytesToRead && (byteOffset + j) < arraySizeBytes; j++) {
                dataWord |= (static_cast<uint64_t>(base[byteOffset + j]) << (j * 8));
            }
            
            // Get the corresponding mask (cycle through mask vector based on chunk position)
            // The mask pattern repeats every LCM(bitsPerEntry, 64) bits = maskVectorSize * 64 bits
            size_t maskIdx = fastChunkIdx % maskVectorSize;
            uint64_t mask = st.continuationBitMask[maskIdx];
            
            // Count slot boundaries (continuation bit = 1) in this chunk
            uint64_t slotBoundaries = dataWord & mask;
            uint32_t slotsInChunk = __builtin_popcountll(slotBoundaries);
            
            slotsCovered += slotsInChunk;
            
            // Update fastScanEntryIdx: each chunk covers 64 bits = 64/bitsPerEntry entries
            fastScanEntryIdx = static_cast<uint32_t>((fastChunkIdx + 1) * 64 / bitsPerEntry);
            if (fastScanEntryIdx > *elementCount) {
                fastScanEntryIdx = *elementCount;
            }
        }
        
        // Now backtrack: start from the last chunk we processed (or a bit before for safety)
        // Recalculate slotsCovered from the beginning up to the backtrack point
        uint32_t startBacktrack = 0;
        if (fastScanEntryIdx > (64 / bitsPerEntry)) {
            startBacktrack = fastScanEntryIdx - static_cast<uint32_t>(64 / bitsPerEntry);
        }
        if (startBacktrack > *elementCount) {
            startBacktrack = *elementCount;
        }
        
        // Recalculate slotsCovered up to startBacktrack
        slotsCovered = 0;
        for (uint32_t i = 0; i < startBacktrack; i++) {
            size_t entryBitOffset = i * bitsPerEntry;
            size_t byteIdx = entryBitOffset / 8;
            size_t bitIdx = entryBitOffset % 8;
            uint8_t entryContinuation = (base[byteIdx] >> bitIdx) & 1;
            
            if (entryContinuation == 1) {
                slotsCovered++;
            }
        }
        
        // Now scan one-by-one from startBacktrack to find exact position
        for (uint32_t i = startBacktrack; i < *elementCount; i++) {
            size_t entryBitOffset = i * bitsPerEntry;
            size_t byteIdx = entryBitOffset / 8;
            size_t bitIdx = entryBitOffset % 8;
            uint8_t entryContinuation = (base[byteIdx] >> bitIdx) & 1;
            
            if (entryContinuation == 1) {
                // This entry ends a slot sequence (slot boundary, non-continuation)
                slotsCovered++;
                if (slotsCovered >= static_cast<uint32_t>(slotCount)) {
                    // We've reached entries for our target slot
                    // Insert at the start of the slot (right after the boundary entry at i)
                    insertPosition = i + 1;
                    
                    // Count how many entries already exist for this slot (to set continuation bits correctly)
                    uint32_t j = i + 1;
                    while (j < *elementCount) {
                        size_t jEntryBitOffset = j * bitsPerEntry;
                        size_t jByteIdx = jEntryBitOffset / 8;
                        size_t jBitIdx = jEntryBitOffset % 8;
                        uint8_t jContinuation = (base[jByteIdx] >> jBitIdx) & 1;
                        entriesForThisSlot++;
                        if (jContinuation == 1) {
                            break;  // End of slot sequence (slot boundary)
                        }
                        j++;
                    }
                    break;
                }
            }
            insertPosition = i + 1;
        }
    }
    
    // Calculate new element count and heap size (16-byte buckets; realloc only when crossing a bucket).
    uint32_t newElementCount = *elementCount + 1;
    size_t newHeapSize = HeapAllocationSize(newElementCount, bitsPerEntry);
    size_t logicalCurrentHeap = HeapAllocationSize(*elementCount, bitsPerEntry);
    const size_t physicalHeapCap = TrlChunkEntriesCapacity(chunk);

    // BISECT THE LOSS. Signature is contOnes==1 regardless of entry count (13, 33, 37),
    // i.e. every prior entry reads zero and only the newest keeps its bit. Count the
    // continuation bits immediately BEFORE the realloc branch and immediately AFTER it: if
    // the count survives, the realloc is innocent and the loss is in the shift or the write;
    // if it collapses, the realloc lost the buffer.
    const bool willRealloc = (newHeapSize > physicalHeapCap);
    uint32_t contBefore = 0;
    // This oracle checks preservation across a real reallocation, not an
    // in-place insert. Recounting every resident entry when capacity already
    // suffices did unused O(chunk entries) work for each deferred hash.
    // Keep the exact before/after oracle whenever reallocation will occur.
    if (willRealloc) {
        for (uint32_t j = 0; j < *elementCount; ++j) {
            const size_t ebo = static_cast<size_t>(j) * bitsPerEntry;
            contBefore += static_cast<uint32_t>((base[ebo / 8] >> (ebo % 8)) & 1u);
        }
    }

    if (newHeapSize > physicalHeapCap) {
        // Release the pin before realloc: Reallocate mints a new handle and
        // inline-frees the old one, so a pin on the old handle would strand.
        entries_pin.reset();
        uint64_t newHandle = TrlEntriesRealloc(chunk.entries_handle, newHeapSize);
        if (newHandle == 0) {
            // Realloc failed: the old handle is untouched and still stored in
            // chunk.entries_handle (freed later by the destructor). No pin held.
            // No packed bytes, bitmap, capacity or entry count have changed.
            DiagnosticScope diagnostic_scope(diagnostics_.context());
            FailIoTerminal(ENOMEM, "trl-insert-growth-allocation", io_retry_owner_);
        }
        TrlStoreEntriesHandle(chunk, newHandle);
        entries_pin.emplace(chunk.entries_handle);
        base = entries_pin->ptr;
        TrlChunkSetEntriesCapacity(chunk, newHeapSize);
        std::memset(base + logicalCurrentHeap, 0, newHeapSize - logicalCurrentHeap);
    }

    if (willRealloc) {
        uint32_t contAfter = 0;
        for (uint32_t j = 0; j < *elementCount; ++j) {
            const size_t ebo = static_cast<size_t>(j) * bitsPerEntry;
            contAfter += static_cast<uint32_t>((base[ebo / 8] >> (ebo % 8)) & 1u);
        }
        if (contAfter != contBefore) {
            LogDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
                axiom::DiagnosticPrintf(log,
                    "[trlmap] FATAL REALLOC LOST DATA: chunk=%llu elementCount=%u bpe=%u "
                    "oldHeap=%zu newHeap=%zu physCap=%zu contBefore=%u contAfter=%u\n",
                    static_cast<unsigned long long>(chunkIdx), *elementCount, bitsPerEntry,
                    logicalCurrentHeap, newHeapSize, physicalHeapCap, contBefore, contAfter);
            });
            std::abort();
        }
    }

    // The allocation window is complete. The remaining shift/pack/count
    // update cannot environmentally fail; publish its bitmap under this same
    // chunk lock. An earlier log/witness append is deliberately not rolled back.
    chunk.bitmap[bitmapByte] |= static_cast<uint8_t>(1U << bitmapBit);

    // Shift entries after insertion point to the right by one entry
    if (insertPosition < *elementCount) {
        size_t srcBitOffset = insertPosition * bitsPerEntry;
        size_t dstBitOffset = (insertPosition + 1) * bitsPerEntry;
        size_t numBitsToShift = (*elementCount - insertPosition) * bitsPerEntry;

        // Shift bits right (from src to dst)
        ShiftBits(base, srcBitOffset, dstBitOffset, numBitsToShift);

        // Clear the insertion area (where we'll write the new entry)
        size_t insertBitOffset = insertPosition * bitsPerEntry;
        for (size_t i = 0; i < bitsPerEntry; i++) {
            size_t clearBitOffset = insertBitOffset + i;
            size_t byteIdx = clearBitOffset / 8;
            size_t bitIdx = clearBitOffset % 8;
            base[byteIdx] &= ~(1 << bitIdx);
        }
    }
    
    // Pack new entry at insertion position: [continuation_bit][lookahead_bits][value_bits]
    size_t entryBitOffset = insertPosition * bitsPerEntry;
    size_t bitPos = 0;
    
    // Pack continuation bit: 0 = continuation (more entries follow), 1 = slot boundary (last entry)
    // If bitmap bit was 0 before insertion → this is the first entry → continuation = 1 (slot boundary)
    // If bitmap bit was 1 before insertion → there are already entries → continuation = 0 (continuation)
    uint64_t newContinuation = continuationBit ? 0 : 1;
    
    // std::cerr << "[DEBUG Put] Packing entry at position " << insertPosition << ":" << std::endl;
    // std::cerr << "  - continuationBit (before insertion)=" << static_cast<int>(continuationBit) << " (0=slot was empty, 1=slot had entries)" << std::endl;
    // std::cerr << "  - newContinuation=" << newContinuation << " (0=continuation, 1=slot boundary)" << std::endl;
    // std::cerr << "  - lookahead=" << static_cast<int>(lookahead) << std::endl;
    // std::cerr << "  - value=" << value << std::endl;
    // std::cerr << "  - lookahead_consumed=0" << std::endl;
    // std::cerr << "  - entryBitOffset=" << entryBitOffset << std::endl;
    // std::cerr << std::flush;
    
    PackBits(base, entryBitOffset + bitPos, newContinuation, 1);
    bitPos += 1;

    // Pack lookahead at this value's valid width (top-w bits, right-aligned;
    // see LevelState::value_widths). Degenerate registry: w == field width.
    const uint64_t localValueForWidth = static_cast<uint64_t>(value - st.cfg.valueMin);
    const uint8_t w_ins = std::min<uint8_t>(
        st.value_widths[static_cast<size_t>(localValueForWidth)],
        st.cfg.lookaheadBits);   // never exceed the field (negative-shift UB)
    PackBits(base, entryBitOffset + bitPos, lookahead >> (lookaheadBits - w_ins), lookaheadBits);
    bitPos += lookaheadBits;

    // Pack value (truncated to valueBits_ width)
    const uint64_t localValue = localValueForWidth;
    uint64_t truncatedValue = localValue &
        ((valueBits >= 64) ? ~0ULL : ((1ULL << valueBits) - 1ULL));
    PackBits(base, entryBitOffset + bitPos, truncatedValue, valueBits);
    bitPos += valueBits;
    
    // When inserting at the start of a slot, we don't need to update any continuation bits:
    // - The new entry gets continuation=0 (if there are existing entries) or continuation=1 (if it's the first)
    // - The last entry in the slot (which has continuation=1) remains unchanged and is still the last entry
    
    // Update element count
    *elementCount = newElementCount;

    entries_pin.reset();
    if (!ValidateChunkLocked(chunk, bitsPerEntry, "insert-post", chunkIdx, diagnostics_.context())) {
        LogDiagnostic(axiom::LogLevel::Info, "routing", [&](std::ostream& log) {
            axiom::DiagnosticPrintf(log,
                         "[trl-validate] insert forensics: slot %llu insertPosition %u "
                         "newElementCount %u continuationBit %u value %u\n",
                         static_cast<unsigned long long>(slot), insertPosition, newElementCount,
                         static_cast<unsigned>(continuationBit), static_cast<unsigned>(value));
        });
        std::abort();
    }

    if (level_packed_entry_counts_ && levelIdx < level_packed_entry_counts_len_) {
        level_packed_entry_counts_[levelIdx].fetch_add(1, std::memory_order_relaxed);
    }
    
    // std::cerr << "[DEBUG Put] After insertion:" << std::endl;
    // std::cerr << "  - insertPosition=" << insertPosition << std::endl;
    // std::cerr << "  - entriesForThisSlot=" << entriesForThisSlot << std::endl;
    // std::cerr << "  - continuationBit=" << continuationBit << std::endl;
    // std::cerr << "  - newContinuation=" << newContinuation << std::endl;
    // std::cerr << "  - lookahead=" << static_cast<int>(lookahead) << std::endl;
    // std::cerr << "  - value=" << value << std::endl;
    // std::cerr << "  - newElementCount=" << newElementCount << std::endl;
    // std::cerr << std::flush;

}

void TRLMap::RemoveOneEntryAt(const Layout& lay, uint64_t chunkIdx, uint32_t entryIndex,
                              uint64_t slot, bool removingLastInSlot) {
    // Runs under the caller's chunk lock (and read-side section); no realloc
    // here, so a scope-lifetime pin is safe (released on every return).
    EntriesPin entriesPin(ChunkAt(lay, chunkIdx).entries_handle);
    uint8_t* data = entriesPin.ptr;
    uint32_t* elementCount = &ChunkAt(lay, chunkIdx).elementCount;
    const uint32_t li = LevelForChunkIdx(lay.levels, chunkIdx);
    const uint32_t bitsPerEntry = lay.levels.empty() ? 0 : lay.levels[li].bitsPerEntry;
    if (data == nullptr || *elementCount == 0 || entryIndex >= *elementCount)
        return;
    size_t entryBitOffset = entryIndex * bitsPerEntry;
    size_t byteIdx = entryBitOffset / 8;
    size_t bitIdx = entryBitOffset % 8;
    uint8_t continuation = (data[byteIdx] >> bitIdx) & 1;
    if (removingLastInSlot) {
        const size_t bitOffsetInChunk = static_cast<size_t>(slot & 1023ULL);
        const size_t bitmapByte = bitOffsetInChunk / 8;
        const size_t bitmapBit = bitOffsetInChunk % 8;
        ChunkAt(lay, chunkIdx).bitmap[bitmapByte] &= static_cast<uint8_t>(~(1U << bitmapBit));
    } else if (continuation == 1 && entryIndex > 0) {
        size_t prevBitOffset = (entryIndex - 1) * bitsPerEntry;
        size_t prevByte = prevBitOffset / 8;
        size_t prevBit = prevBitOffset % 8;
        data[prevByte] |= (1 << prevBit);
    }
    size_t srcBitOffset = (entryIndex + 1) * bitsPerEntry;
    size_t dstBitOffset = entryIndex * bitsPerEntry;
    size_t numBits = (*elementCount - entryIndex - 1) * bitsPerEntry;
    if (numBits > 0)
        ShiftBits(data, srcBitOffset, dstBitOffset, numBits);
    (*elementCount)--;
    if (level_packed_entry_counts_ && li < level_packed_entry_counts_len_) {
        level_packed_entry_counts_[li].fetch_sub(1, std::memory_order_relaxed);
    }
}

size_t TRLMap::GetSerializedChunkSize(uint64_t chunkIdx) {
    RcuReadGuard rcu;
    const Layout& lay = *rcu_dereference(layout_);
    if (chunkIdx >= lay.num_chunks) return 0;
    LockLayoutChunk(lay, chunkIdx);
    size_t sz = GetSerializedChunkSizeLocked(lay, chunkIdx);
    UnlockLayoutChunk(lay, chunkIdx);
    return sz;
}

size_t TRLMap::SerializeChunk(uint64_t chunkIdx, uint8_t* out, size_t outCapacity) {
    if (out == nullptr && outCapacity == 0) return GetSerializedChunkSize(chunkIdx);
    RcuReadGuard rcu;
    const Layout& lay = *rcu_dereference(layout_);
    if (chunkIdx >= lay.num_chunks) return 0;
    LockLayoutChunk(lay, chunkIdx);
    size_t written = SerializeChunkLocked(lay, chunkIdx, out, outCapacity);
    UnlockLayoutChunk(lay, chunkIdx);
    return written;
}

bool TRLMap::DeserializeChunk(uint64_t chunkIdx, const uint8_t* data, size_t dataLen) {
    RcuReadGuard rcu;
    const Layout& lay = *rcu_dereference(layout_);
    if (chunkIdx >= lay.num_chunks || data == nullptr ||
        dataLen < TRLMAP_CHUNK_HEADER_SIZE + axiom::kTrlChunkBitmapBytes) return false;
    // WRITE path: restoring a checkpoint into this chunk. Returning false on a null segment
    // (what this did) silently drops the chunk's routes on replay -- with a lazy table every
    // not-yet-written chunk is null, so that would be most of them. Attach instead.
    if (!LayoutChunkSegmentAttached(lay, chunkIdx) &&
        EnsureSegment(lay, chunkIdx) == nullptr) {
        return false;   // allocation failure: caller's restore fails loudly
    }
    uint64_t storedChunkIdx = ReadUint64LE(data);
    uint8_t bitsPerEntry = data[8];
    uint32_t ec = ReadUint32LE(data + 9);
    const uint32_t li = LevelForChunkIdx(lay.levels, chunkIdx);
    const uint32_t expectedBitsPerEntry = lay.levels.empty() ? 0 : lay.levels[li].bitsPerEntry;
    if (storedChunkIdx != chunkIdx || static_cast<uint32_t>(bitsPerEntry) != expectedBitsPerEntry) return false;
    size_t entryBytes = CalculateAllocationSize(ec, expectedBitsPerEntry);
    if (dataLen < TRLMAP_CHUNK_HEADER_SIZE + axiom::kTrlChunkBitmapBytes + entryBytes) return false;
    LockLayoutChunk(lay, chunkIdx);
    Chunk& chunk = ChunkAt(lay, chunkIdx);
    const uint32_t old_entries = chunk.elementCount;
    auto publish_entry_delta = [&](uint32_t new_entries) {
        if (!level_packed_entry_counts_ || li >= level_packed_entry_counts_len_)
            return;
        if (new_entries >= old_entries) {
            level_packed_entry_counts_[li].fetch_add(
                static_cast<uint64_t>(new_entries - old_entries),
                std::memory_order_relaxed);
        } else {
            level_packed_entry_counts_[li].fetch_sub(
                static_cast<uint64_t>(old_entries - new_entries),
                std::memory_order_relaxed);
        }
    };
    std::memcpy(chunk.bitmap.data(), data + TRLMAP_CHUNK_HEADER_SIZE, axiom::kTrlChunkBitmapBytes);
    if (ec == 0) {
        TrlStoreElementCount(chunk, 0);
        publish_entry_delta(0);
        UnlockLayoutChunk(lay, chunkIdx);
        return true;
    }
    size_t neededHeap = HeapAllocationSize(ec, expectedBitsPerEntry);
    size_t physicalHeapCap = TrlChunkEntriesCapacity(chunk);
    if (neededHeap > physicalHeapCap) {
        // No pin held across realloc; rinne_hrealloc(0, ...) allocates fresh.
        uint64_t newHandle = TrlEntriesRealloc(chunk.entries_handle, neededHeap);
        if (newHandle == 0) {
            UnlockLayoutChunk(lay, chunkIdx);
            return false;
        }
        TrlStoreEntriesHandle(chunk, newHandle);
        TrlChunkSetEntriesCapacity(chunk, neededHeap);
    } else if (chunk.entries_handle != 0) {
        TrlChunkSetEntriesCapacity(chunk, physicalHeapCap);
    }
    uint8_t* dst = PinEntries(chunk.entries_handle);
    std::memcpy(dst, data + TRLMAP_CHUNK_HEADER_SIZE + axiom::kTrlChunkBitmapBytes, entryBytes);
    ReleaseEntries(chunk.entries_handle);
    TrlStoreElementCount(chunk, ec);
    publish_entry_delta(ec);
    UnlockLayoutChunk(lay, chunkIdx);
    return true;
}

void TRLMap::DumpChunk(uint64_t chunkIdx) {
    RcuReadGuard rcu;
    const Layout& lay = *rcu_dereference(layout_);
    if (chunkIdx >= lay.num_chunks) {
        // std::cerr << "[DUMP] Invalid chunk index: " << chunkIdx << std::endl;
        return;
    }
    LockLayoutChunk(lay, chunkIdx);
    Chunk* loaded_chunk = LoadLayoutChunk(lay, chunkIdx);
    if (loaded_chunk == nullptr) {
        UnlockLayoutChunk(lay, chunkIdx);
        return;
    }
    Chunk& chunk = *loaded_chunk;
    uint8_t* targetArray = PinEntries(chunk.entries_handle);
    uint32_t elementCount = chunk.elementCount;
    const uint32_t li = LevelForChunkIdx(lay.levels, chunkIdx);
    const uint32_t bitsPerEntry = lay.levels.empty() ? 0 : lay.levels[li].bitsPerEntry;
    const uint8_t lookaheadBits = lay.levels.empty() ? 0 : lay.levels[li].cfg.lookaheadBits;
    const uint8_t valueBits = lay.levels.empty() ? 0 : lay.levels[li].cfg.valueBits;
    
    // std::cerr << "[DUMP] Chunk " << chunkIdx << ":" << std::endl;
    // std::cerr << "  elementCount=" << elementCount << std::endl;
    // std::cerr << "  bitsPerEntry=" << bitsPerEntry << std::endl;
    
    if (targetArray == nullptr || elementCount == 0) {
        // std::cerr << "  (empty chunk)" << std::endl;
        ReleaseEntries(chunk.entries_handle);
        UnlockLayoutChunk(lay, chunkIdx);
        return;
    }
    
    // std::cerr << "  Entries:" << std::endl;
    for (uint32_t i = 0; i < elementCount; i++) {
        size_t entryBitOffset = i * bitsPerEntry;
        
        // Unpack continuation bit
        uint64_t continuation = UnpackBits(targetArray, entryBitOffset, 1);
        size_t bitPos = 1;
        
        // Unpack lookahead
        uint64_t entryLookahead = UnpackBits(targetArray, entryBitOffset + bitPos, lookaheadBits);
        bitPos += lookaheadBits;
        
        // Unpack value
        uint64_t entryValue = UnpackBits(targetArray, entryBitOffset + bitPos, valueBits);
        bitPos += valueBits;
        
        
        // std::cerr << "    Entry " << i << ": continuation=" << continuation 
        //           << " lookahead=" << entryLookahead 
        //           << " value=" << entryValue
        //           << " consumed=" << consumed << std::endl;
        (void)continuation;
        (void)entryLookahead;
        (void)entryValue;
    }
    // std::cerr << std::flush;

    ReleaseEntries(chunk.entries_handle);
    UnlockLayoutChunk(lay, chunkIdx);
}

/* TEMPORARILY COMMENTED OUT FOR TESTING
void TRLMap::HandleCompaction(const uint8_t* key, size_t keyLen,
                              const uint16_t* oldBucketIDs, size_t oldBucketIDCount,
                              uint16_t newBucketID) {
    uint64_t hash = HashKey(key, keyLen);
    uint64_t slot = hash >> (64 - bitSpacePower_);
    
    uint8_t lookahead = static_cast<uint8_t>((hash >> (64 - bitSpacePower_ - (8 - lookaheadConsumed_))) % (1ULL << (8 - lookaheadConsumed_)));
    uint64_t bitOffset = TrlSlotBitOffsetInChunk(slot);

    uint64_t chunkIdx = TrlSlotChunkIndex(slot);
    LockChunk(chunkIdx);
    
    // Check if bitmap bit is set - if not, return (not found)
    if ((bitmap_[slot / 8] & (1 << (slot % 8))) == 0) {
        UnlockChunk(chunkIdx);
        return;
    }
    
    // Get chunk data
    uint8_t* chunk = chunks_[chunkIdx].data;
    if (chunk == nullptr) {
        UnlockChunk(chunkIdx);
        return;
    }
    
    // Count bits set to 1 in global bitmap for this chunk up to bit offset
    uint64_t chunkStartSlot = chunkIdx * kTrlSlotsPerChunk;
    uint64_t startByte = chunkStartSlot / 8;
    uint64_t endSlot = chunkStartSlot + bitOffset;
    uint64_t endByte = endSlot / 8;
    uint64_t endBitPos = endSlot % 8;
    
    int count = 0;
    // Count full bytes
    for (uint64_t i = startByte; i < endByte; i++) {
        count += PopCount8(bitmap_[i]);
    }
    // Count bits in the last byte up to endBitPos
    uint8_t lastByte = bitmap_[endByte];
    uint8_t lastByteStripped = lastByte & (0xFF >> (7 - endBitPos));
    count += PopCount8(lastByteStripped);
    
    // Advance to the starting position of the entries mapping to the key's slot
    int countCovered = 0;
    uint16_t entriesCovered = 0;
    size_t i = 2;
    while (countCovered < count - 1) {
        int continuation = (chunk[i] & 0b01000000) >> 6;
        countCovered += (1 - continuation);
        // Advance by 3 if it is a 2-byte entry, 2 otherwise
        i += 2 + ((chunk[i] & 0b10000000) >> 7);
        entriesCovered++;
    }
    
    uint16_t numEntries = ReadUint16BE(chunk);
    size_t entryBytesOffset = chunks_[chunkIdx].size - ((numEntries + 7) / 8);
    uint8_t* entryBytes = chunk + entryBytesOffset;
    
    // Save insert point before iterating
    size_t insertPoint = i;
    
    // Iterate through the entries to zero out old bucket IDs
    bool stop = false;
    uint16_t currentEntriesCovered = entriesCovered;
    
    while (!stop && i < chunks_[chunkIdx].size - ((numEntries + 7) / 8)) {
        uint16_t size = 1 + ((chunk[i] & 0b10000000) >> 7);
        stop = ((chunk[i] & 0b01000000) >> 6) == 0;
        
        uint8_t lookaheadConsumed = (entryBytes[currentEntriesCovered / 8] >> (currentEntriesCovered % 8)) & 1;
        
        // Check if lookahead matches
        if ((chunk[i + size] << lookaheadConsumed) == (lookahead << lookaheadConsumed)) {
            // Extract value
            uint16_t value = static_cast<uint16_t>((chunk[i] & 0b00111111) << (8 * (size - 1))) + 
                             static_cast<uint16_t>(chunk[i + 1]) * (size - 1);
            
            // Check if value is in oldBucketIDs array
            bool found = false;
            for (size_t j = 0; j < oldBucketIDCount; j++) {
                if (oldBucketIDs[j] == value) {
                    found = true;
                    break;
                }
            }
            
            if (found) {
                // Zero out the entry: clear bits 0-5 of chunk[i] and chunk[i+1] if size == 2
                chunk[i] &= 0b11000000;  // Keep only continuation and size bits
                if (size == 2) {
                    chunk[i + 1] = 0;  // Clear low byte
                }
            }
        }
        
        i += size + 1;
        currentEntriesCovered++;
    }
    
    // Skip insertion if new bucket ID is 0
    if (newBucketID == 0) {
        UnlockChunk(chunkIdx);
        return;
    }
    
    // Insert new bucket ID entry
    int sizeToPut = 2;
    bool isSmall = newBucketID > 63;
    if (isSmall) {
        sizeToPut = 3;
    }
    
    int extraSize = static_cast<int>((numEntries + 8) / 8 - (numEntries + 7) / 8);
    
    size_t currentSize = chunks_[chunkIdx].size;
    
    if (currentSize + sizeToPut + extraSize > chunks_[chunkIdx].capacity) {
        // Reallocate chunk
        size_t newSize = currentSize + sizeToPut + extraSize;
        chunks_[chunkIdx].capacity = RoundUpTo16(newSize);
        uint8_t* newChunk = static_cast<uint8_t*>(std::realloc(chunk, chunks_[chunkIdx].capacity));
        if (newChunk == nullptr) {
            UnlockChunk(chunkIdx);
            return;
        }
        
        if (newChunk != chunk) {
            chunk = newChunk;
            chunks_[chunkIdx].data = chunk;
        }
        
        // Move data after insertion point
        std::memmove(chunk + insertPoint + sizeToPut, chunk + insertPoint, currentSize - insertPoint);
        
        // Insert new entry with continuation bit set (0b01000000)
        if (isSmall) {
            WriteUint16BE(chunk + insertPoint, newBucketID);
            chunk[insertPoint] |= 0b01000000 | 0b10000000;  // continuation + size bit
            chunk[insertPoint + 2] = lookahead;
        } else {
            chunk[insertPoint] = static_cast<uint8_t>(newBucketID) | 0b01000000;  // continuation bit
            chunk[insertPoint + 1] = lookahead;
        }
        
        chunks_[chunkIdx].size = newSize;
    } else {
        // Extend chunk in place
        size_t newSize = currentSize + sizeToPut + extraSize;
        
        // Shift data after insertion point to the right
        std::memmove(chunk + insertPoint + sizeToPut, chunk + insertPoint, currentSize - insertPoint);
        
        // Insert new entry with continuation bit set
        if (isSmall) {
            WriteUint16BE(chunk + insertPoint, newBucketID);
            chunk[insertPoint] |= 0b01000000 | 0b10000000;  // continuation + size bit
            chunk[insertPoint + 2] = lookahead;
        } else {
            chunk[insertPoint] = static_cast<uint8_t>(newBucketID) | 0b01000000;  // continuation bit
            chunk[insertPoint + 1] = lookahead;
        }
        
        chunks_[chunkIdx].size = newSize;
    }
    
    // Shift bits for lookahead consumption tracking to the right
    entryBytesOffset = chunks_[chunkIdx].size - ((numEntries + 8) / 8);
    entryBytes = chunk + entryBytesOffset;
    size_t entryBytesLen = (numEntries + 8) / 8;
    
    // Use stack buffer for small sizes, heap for large sizes
    const size_t STACK_BUFFER_SIZE = 256;
    uint8_t stackBuffer[STACK_BUFFER_SIZE];
    uint8_t* newEntryBytes;
    bool useStack = entryBytesLen <= STACK_BUFFER_SIZE;
    
    if (useStack) {
        newEntryBytes = stackBuffer;
        std::memset(newEntryBytes, 0, entryBytesLen);
    } else {
        newEntryBytes = static_cast<uint8_t*>(std::malloc(entryBytesLen));
        if (newEntryBytes == nullptr) {
            UnlockChunk(chunkIdx);
            return;
        }
        std::memset(newEntryBytes, 0, entryBytesLen);
    }
    
    // Copy bits before entriesCovered
    std::memcpy(newEntryBytes, entryBytes, entriesCovered / 8);
    // Zero out the bit corresponding to the new entry (at entriesCovered position)
    newEntryBytes[entriesCovered / 8] &= ~(1 << (entriesCovered % 8));
    // Shift bits after entriesCovered to the right
    for (uint16_t j = entriesCovered; j < numEntries; j++) {
        uint8_t entryBit = (entryBytes[j / 8] >> (j % 8)) & 1;
        newEntryBytes[(j + 1) / 8] |= entryBit << ((j + 1) % 8);
    }
    
    std::memcpy(entryBytes, newEntryBytes, entryBytesLen);
    
    if (!useStack) {
        std::free(newEntryBytes);
    }
    
    // Update numEntries
    WriteUint16BE(chunk, numEntries + 1);
    
    UnlockChunk(chunkIdx);
}
*/

/* TEMPORARILY COMMENTED OUT FOR TESTING
void TRLMap::CleanupChunk(uint64_t chunkIdx) {
    LockChunk(chunkIdx);
    
    if (chunks_[chunkIdx].data == nullptr) {
        UnlockChunk(chunkIdx);
        return; // Chunk already empty
    }
    
    uint8_t* chunk = chunks_[chunkIdx].data;
    
    uint16_t numEntries = ReadUint16BE(chunk);
    
    // Build new chunk data, removing zeroed entries
    uint16_t newNumEntries = 0;
    size_t newChunkSize = 2;  // Start with 2 bytes for numEntries
    const size_t MAX_CHUNK_SIZE = chunks_[chunkIdx].capacity;
    uint8_t* newChunkData = static_cast<uint8_t*>(std::malloc(MAX_CHUNK_SIZE));
    if (newChunkData == nullptr) {
        UnlockChunk(chunkIdx);
        return; // Allocation failure
    }
    
    // Initialize numEntries to 0 (will be updated later)
    WriteUint16BE(newChunkData, 0);
    
    // Calculate size for new entryBytes (will be recalculated, but allocate max needed)
    size_t maxNewEntryBytesSize = (numEntries + 7) / 8;
    uint8_t* newEntryBytes = static_cast<uint8_t*>(std::malloc(maxNewEntryBytesSize));
    if (newEntryBytes == nullptr) {
        std::free(newChunkData);
        UnlockChunk(chunkIdx);
        return; // Allocation failure
    }
    std::memset(newEntryBytes, 0, maxNewEntryBytesSize);
    
    // Track which boundaries (bitmap positions) have entries
    // Each boundary corresponds to a slot in the bitmap
    // We need to track: boundary index -> has entries (before and after cleanup)
    std::vector<bool> boundariesHaveEntries;
    int currentBoundary = -1;
    
    // First pass: iterate through old entries to track boundaries
    for (size_t i = 2; i < chunks_[chunkIdx].size - ((numEntries + 7) / 8); ) {
        int continuation = (chunk[i] & 0b01000000) >> 6;
        if (continuation == 0) {
            // New boundary (new slot)
            currentBoundary++;
            if (static_cast<size_t>(currentBoundary) >= boundariesHaveEntries.size()) {
                boundariesHaveEntries.push_back(false);
            }
        }
        
        uint16_t size = 1 + ((chunk[i] & 0b10000000) >> 7);
        uint16_t value = static_cast<uint16_t>((chunk[i] & 0b00111111) << (8 * (size - 1))) + 
                         static_cast<uint16_t>(chunk[i + 1]) * (size - 1);
        
        if (value != 0 && currentBoundary >= 0) {
            boundariesHaveEntries[currentBoundary] = true;
        }
        
        // Advance by 2 + (size bit): matches Go code i += 2 + int((chunk[i]&0b10000000)>>7)
        i += 2 + ((chunk[i] & 0b10000000) >> 7);
    }
    
    // Second pass: build new chunk and track which boundaries still have entries
    std::vector<bool> newBoundariesHaveEntries(boundariesHaveEntries.size(), false);
    currentBoundary = -1;
    
    // Iterate through all entries in the chunk again to build new chunk
    for (size_t i = 2; i < chunks_[chunkIdx].size - ((numEntries + 7) / 8); ) {
        int continuation = (chunk[i] & 0b01000000) >> 6;
        if (continuation == 0) {
            // New boundary (new slot)
            currentBoundary++;
        }
        
        uint16_t size = 1 + ((chunk[i] & 0b10000000) >> 7);
        uint16_t value = static_cast<uint16_t>((chunk[i] & 0b00111111) << (8 * (size - 1))) + 
                         static_cast<uint16_t>(chunk[i + 1]) * (size - 1);
        
        if (value != 0) {
            // Entry is not zeroed, keep it
            if (newChunkSize + size + 1 > MAX_CHUNK_SIZE) {
                // Chunk too large, break
                break;
            }
            
            // Track that this boundary has entries in new chunk
            if (currentBoundary >= 0 && static_cast<size_t>(currentBoundary) < newBoundariesHaveEntries.size()) {
                newBoundariesHaveEntries[currentBoundary] = true;
            }
            
            // Copy entry to new chunk (matches Go: append(newChunkData, chunk[i], chunk[i+1], ...))
            newChunkData[newChunkSize] = chunk[i];
            newChunkData[newChunkSize + 1] = chunk[i + 1];
            if (size == 2) {
                newChunkData[newChunkSize + 2] = chunk[i + 2];
            }
            
            // Update entryBytes for this entry
            newEntryBytes[newNumEntries / 8] |= 1 << (newNumEntries % 8);
            
            newChunkSize += size + 1;
            newNumEntries++;
        }
        
        // Advance by 2 + (size bit): matches Go code i += 2 + int((chunk[i]&0b10000000)>>7)
        i += 2 + ((chunk[i] & 0b10000000) >> 7);
    }
    
    // If chunk is empty, deallocate it
    if (newNumEntries == 0) {
        std::free(chunks_[chunkIdx].data);
        chunks_[chunkIdx].data = nullptr;
        chunks_[chunkIdx].size = 0;
        chunks_[chunkIdx].capacity = 0;
        std::free(newChunkData);
        std::free(newEntryBytes);
        UnlockChunk(chunkIdx);
        return;
    }
    
    // Calculate new entryBytes size
    size_t newEntryBytesSize = (newNumEntries + 7) / 8;
    size_t finalChunkSize = newChunkSize + newEntryBytesSize;
    
    // Reallocate if needed to fit entryBytes
    if (finalChunkSize > MAX_CHUNK_SIZE) {
        std::free(newChunkData);
        std::free(newEntryBytes);
        UnlockChunk(chunkIdx);
        return; // Can't fit
    }
    
    // Copy entryBytes to end of new chunk
    std::memcpy(newChunkData + newChunkSize, newEntryBytes, newEntryBytesSize);
    
    // Update numEntries
    WriteUint16BE(newChunkData, newNumEntries);
    
    // Free old chunk and update
    std::free(chunks_[chunkIdx].data);
    chunks_[chunkIdx].data = newChunkData;
    chunks_[chunkIdx].size = finalChunkSize;
    chunks_[chunkIdx].capacity = RoundUpTo16(finalChunkSize);
    
    // Reallocate to actual size if needed
    if (chunks_[chunkIdx].capacity > finalChunkSize) {
        uint8_t* resized = static_cast<uint8_t*>(std::realloc(newChunkData, chunks_[chunkIdx].capacity));
        if (resized != nullptr) {
            chunks_[chunkIdx].data = resized;
        }
    }
    
    std::free(newEntryBytes);
    
    // Zero out bits in global bitmap for positions that have no remaining entries
    // Map boundaries back to bitmap slots
    uint64_t chunkStartSlot = chunkIdx * kTrlSlotsPerChunk;
    int boundaryIndex = 0;
    
    // Count bits in bitmap to map boundaries to slots
    for (size_t slot = chunkStartSlot; slot < chunkStartSlot + kTrlSlotsPerChunk && 
         static_cast<size_t>(boundaryIndex) < boundariesHaveEntries.size(); slot++) {
        // Check if this slot has a bit set in the bitmap
        if ((bitmap_[slot / 8] & (1 << (slot % 8))) != 0) {
            // This slot corresponds to boundaryIndex
            if (boundariesHaveEntries[boundaryIndex] && !newBoundariesHaveEntries[boundaryIndex]) {
                // This boundary had entries before but has none now - zero out the bit
                bitmap_[slot / 8] &= ~(1 << (slot % 8));
            }
            boundaryIndex++;
        }
    }
    
    UnlockChunk(chunkIdx);
}
*/

} // namespace axiom
