#include "database.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <shared_mutex>
#include <thread>
#include <vector>

#include <unistd.h>

namespace axiom {

// Hold the same lifetime token as a Get which registered on the active set
// immediately before rotation. This makes the publication -> source-retirement
// interval deterministic without adding a production timing hook.
struct FlushOwnershipTestPeer {
    static MemtableSet* PinActiveSet(Database& db) {
        std::shared_lock<std::shared_mutex> lock(db.active_set_mutex_);
        MemtableSet* set = db.active_memtable_set_.load(
            std::memory_order_acquire);
        if (set != nullptr) set->AddReader();
        return set;
    }

    static size_t PublishedBucketCount(const Database& db) {
        std::shared_lock<std::shared_mutex> lock(db.bucket_metadata_mutex_);
        return db.bucket_metadata_.size();
    }

    static bool ImmutableSourceRegistered(const Database& db,
                                          const MemtableSet* target) {
        std::lock_guard<std::mutex> lock(db.flush_queue_mutex_);
        for (const auto& item : db.flush_queue_)
            if (item.first == target) return true;
        return std::find(db.flushing_sets_.begin(), db.flushing_sets_.end(),
                         target) != db.flushing_sets_.end();
    }
};

}  // namespace axiom

namespace {

std::array<uint8_t, 8> Encode(uint64_t value) {
    std::array<uint8_t, 8> bytes{};
    for (size_t i = 0; i < bytes.size(); ++i) {
        bytes[bytes.size() - 1 - i] = static_cast<uint8_t>(value);
        value >>= 8;
    }
    return bytes;
}

bool ReadValue(axiom::Database& db, uint64_t key_number,
               const std::array<uint8_t, 32>& expected) {
    const auto key = Encode(key_number);
    std::vector<uint8_t> actual;
    std::error_code ec;
    return db.Get(key.data(), key.size(), actual, ec) && !ec &&
           actual.size() == expected.size() &&
           std::memcmp(actual.data(), expected.data(), expected.size()) == 0;
}

}  // namespace

int main() {
    // The test is about memory/run ownership, not direct-I/O support on /tmp.
    ::setenv("AXIOM_WAL_DIRECT", "0", 1);
    ::setenv("AXIOM_WAL_SFR", "0", 1);

    const std::filesystem::path data_dir =
        std::filesystem::temp_directory_path() /
        ("axiom-flush-handoff-" + std::to_string(::getpid()));
    struct Cleanup {
        std::filesystem::path path;
        ~Cleanup() {
            std::error_code ec;
            std::filesystem::remove_all(path, ec);
        }
    } cleanup{data_dir};
    std::error_code remove_ec;
    std::filesystem::remove_all(data_dir, remove_ec);

    axiom::DatabaseConfig config;
    config.data_directory = data_dir.string();
    config.size_tiered = true;
    config.fused_l0_promotion = false;
    config.coalesced_l0_flush = false;
    // One run must remain in L0 so this test observes eligibility directly
    // rather than racing a real merge which consumes it.
    config.k_l0 = 8;
    config.k_general = 4;
    config.l0_max_generations = 4;
    config.num_memtables = 2;
    config.adaptive_memtable_shards = false;
    config.max_memtable_size = 1u << 20;
    config.memtable_pipeline_budget_bytes = 16u << 20;
    config.memtable_expected_entry_bytes = 64;
    config.max_immutable_memtable_sets = 2;
    config.flush_backlog_slowdown_sets = 1;
    config.flush_backlog_stop_sets = 2;
    config.delayed_write_bytes_per_sec = 0;
    config.num_flush_threads = 1;
    config.num_flush_sort_threads = 1;
    config.num_compaction_threads = 1;
    config.merge_partitions = 1;
    config.trlmap_bit_space_power = 12;
    config.trlmap_lookahead_bits = 8;
    config.malloc_trim_interval_ms = 0;

    constexpr uint64_t kRecords = 4096;
    constexpr uint64_t kProbeKey = kRecords / 2;
    std::array<uint8_t, 32> expected_probe{};

    {
        axiom::Database db(config);
        for (uint64_t i = 0; i < kRecords; ++i) {
            const auto key = Encode(i);
            std::array<uint8_t, 32> value{};
            const auto version = Encode(i + 1);
            std::copy(version.begin(), version.end(), value.begin());
            std::copy(key.begin(), key.end(), value.begin() + 8);
            std::fill(value.begin() + 16, value.end(),
                      static_cast<uint8_t>(i * 131u));
            if (std::error_code ec = db.Put(
                    key.data(), key.size(), value.data(), value.size())) {
                std::cerr << "Put failed at " << i << ": "
                          << ec.message() << '\n';
                return 1;
            }
            if (i == kProbeKey) expected_probe = value;
        }

        axiom::MemtableSet* pinned =
            axiom::FlushOwnershipTestPeer::PinActiveSet(db);
        if (pinned == nullptr) {
            std::cerr << "could not pin the active memtable set\n";
            return 1;
        }

        std::atomic<bool> flush_done{false};
        std::thread flusher([&] {
            db.ForceFlush();
            flush_done.store(true, std::memory_order_release);
        });

        const auto deadline = std::chrono::steady_clock::now() +
                              std::chrono::seconds(20);
        while ((axiom::FlushOwnershipTestPeer::PublishedBucketCount(db) == 0 ||
                axiom::FlushOwnershipTestPeer::ImmutableSourceRegistered(
                    db, pinned)) &&
               std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }

        bool ok = true;
        if (axiom::FlushOwnershipTestPeer::PublishedBucketCount(db) == 0 ||
            axiom::FlushOwnershipTestPeer::ImmutableSourceRegistered(
                db, pinned)) {
            std::cerr << "flush did not publish and detach its source before "
                         "the deadline\n";
            ok = false;
        } else {
            // Publication makes the disk copy readable, but the pinned source
            // owner prevents its destruction. The allocator must therefore
            // still hide the run from compaction scheduling.
            const auto complete =
                db.GetBucketIdAllocator()->GetCompleteRunsInTier(0);
            if (!complete.empty()) {
                std::cerr << "L0 run became compaction-eligible while its "
                             "source MemtableSet was still reader-pinned\n";
                ok = false;
            }
            if (flush_done.load(std::memory_order_acquire)) {
                std::cerr << "flush retired a reader-pinned source set\n";
                ok = false;
            }
            if (!ReadValue(db, kProbeKey, expected_probe)) {
                std::cerr << "published disk copy was not readable during "
                             "the ownership handoff\n";
                ok = false;
            }
        }

        pinned->ReleaseReader();
        flusher.join();

        const auto complete =
            db.GetBucketIdAllocator()->GetCompleteRunsInTier(0);
        if (complete.size() != 1) {
            std::cerr << "L0 run did not become eligible after source "
                         "retirement: complete=" << complete.size() << '\n';
            ok = false;
        }
        const auto memory = db.GetMemtableMemoryStats();
        if (memory.immutable_sets != 0) {
            std::cerr << "immutable source remained registered after handoff\n";
            ok = false;
        }
        if (!ReadValue(db, kProbeKey, expected_probe)) {
            std::cerr << "value unreadable after ownership handoff\n";
            ok = false;
        }
        db.Shutdown();
        if (!ok) return 1;
    }

    // Restart reconstructs the run as complete from its durable metadata. This
    // also catches a WAL-retirement reorder which exposes neither copy.
    {
        axiom::Database reopened(config);
        if (!ReadValue(reopened, kProbeKey, expected_probe)) {
            std::cerr << "value unreadable after ownership-handoff restart\n";
            return 1;
        }
        reopened.Shutdown();
    }

    std::cout << "flush-to-compaction ownership handoff test passed\n";
    return 0;
}
