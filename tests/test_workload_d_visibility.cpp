#include "database.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <mutex>
#include <random>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include <unistd.h>

namespace {

std::array<uint8_t, 8> Encode(uint64_t value) {
    std::array<uint8_t, 8> bytes{};
    for (size_t i = 0; i < bytes.size(); ++i) {
        bytes[bytes.size() - 1 - i] = static_cast<uint8_t>(value);
        value >>= 8;
    }
    return bytes;
}

uint64_t FnvHash(uint64_t value) {
    uint64_t hash = UINT64_C(0xcbf29ce484222325);
    for (unsigned i = 0; i < 8; ++i) {
        hash ^= value & 0xffu;
        hash *= UINT64_C(1099511628211);
        value >>= 8;
    }
    return hash;
}

std::array<uint8_t, 8> MakeKey(uint64_t logical_key) {
    // The TurtleKV workload inherits YCSB's default insertorder=hashed, then
    // encodes that FNV result as uint64be.
    return Encode(FnvHash(logical_key));
}

std::array<uint8_t, 134> MakeValue(uint64_t key) {
    // The configured field payload is 120 bytes, but Axiom stores YCSB's field
    // envelope too: u32 name length + "field0" + u32 value length = 134 bytes.
    std::array<uint8_t, 134> value{};
    const uint32_t name_len = 6;
    const uint32_t payload_len = 120;
    std::memcpy(value.data(), &name_len, sizeof(name_len));
    std::memcpy(value.data() + 4, "field0", name_len);
    std::memcpy(value.data() + 10, &payload_len, sizeof(payload_len));
    uint64_t state = key ^ UINT64_C(0x9e3779b97f4a7c15);
    for (size_t i = 14; i < value.size(); ++i) {
        state ^= state >> 12;
        state ^= state << 25;
        state ^= state >> 27;
        value[i] = static_cast<uint8_t>(state);
    }
    return value;
}

bool ValidValue(uint64_t key, const std::vector<uint8_t>& value) {
    if (value.size() != 134) return false;
    const auto expected = MakeValue(key);
    return std::memcmp(value.data(), expected.data(), expected.size()) == 0;
}

}  // namespace

int main() {
    ::setenv("AXIOM_WAL_DIRECT", "0", 1);
    ::setenv("AXIOM_WAL_SFR", "0", 1);
    ::setenv("AXIOM_TRLMAP_LAZY_SEGS", "1", 1);
    ::setenv("AXIOM_READ_FAILURE_FLIGHT", "1", 1);
    const bool full_shape =
        std::getenv("AXIOM_WORKLOAD_D_FULL_SHAPE") != nullptr;

    const std::filesystem::path data_dir =
        std::filesystem::temp_directory_path() /
        ("axiom-workload-d-visibility-" + std::to_string(::getpid()));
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
    config.disable_wal = true;
    config.fused_l0_promotion = false;
    config.coalesced_l0_flush = false;
    config.k_l0 = 8;
    config.k_general = 8;
    config.l0_max_generations = 4;
    config.num_memtables = 8;
    config.adaptive_memtable_shards = false;
    config.max_memtable_size = 256u << 10;
    config.memtable_pipeline_budget_bytes = 48u << 20;
    config.memtable_expected_entry_bytes = 128;
    config.max_immutable_memtable_sets = 4;
    config.flush_backlog_slowdown_sets = 2;
    config.flush_backlog_stop_sets = 4;
    config.delayed_write_bytes_per_sec = 0;
    config.num_flush_threads = 4;
    config.num_flush_sort_threads = 4;
    config.num_compaction_threads = 4;
    config.merge_partitions = 2;
    // Scaled-down K=33 geometry: the same split/repack occurs after roughly
    // two flushes instead of requiring production's 1.24M routes in one level.
    config.trlmap_bit_space_power = 14;
    config.trlmap_lookahead_bits = 19;
    config.trlmap_governor_fill_target = 0.785;
    config.trlmap_governor_fpr = 0.05;
    config.trlmap_widen_poll_ms = 1;
    config.chunk_num_pages = 1;
    config.malloc_trim_interval_ms = 0;

    if (full_shape) {
        // Exact 400M evaluation's foreground generation geometry. The old
        // 400M durable body does not affect which L0 routing level receives
        // 400M..420M, so omit it while retaining the failing 15.2M transition.
        config.num_memtables = 32;
        // The real 128-client run observed enough writers to remain at 32.
        // This reproducer has eight dedicated insert threads, so pin it rather
        // than letting that lower thread count shrink subsequent generations.
        config.adaptive_memtable_shards = false;
        config.max_memtable_size = 11960320;
        config.memtable_pipeline_budget_bytes = 637534208;
        config.num_flush_threads = 8;
        config.num_flush_sort_threads = 0;
        config.trlmap_bit_space_power = 24;
        config.trlmap_lookahead_bits = 8;
        // The omitted 400M base normally drives global K to 33 at p=.05.
        // For a 20M-only database, p=.0025 yields the same K=33 contract and
        // therefore the same newborn L3 20/13 geometry.
        config.trlmap_governor_fpr = 0.0025;
        config.trlmap_widen_poll_ms = 100;
        config.chunk_num_pages = 1024;
        config.malloc_trim_interval_ms = 1000;
    }

    constexpr uint64_t kKeyBase = 400000000;
    const size_t writers_count = 8;
    const size_t readers_count = full_shape ? 120 : 16;
    // A fresh database starts at the beginning of an L0 cycle, whereas the
    // measured run inherited a partially filled cycle from its 400M load.
    // Twenty-six million reaches the same fourth L0 generation and leaves
    // ample read overlap after its first governor migration.
    uint64_t insertions = full_shape ? 26000000 : 1500000;
    if (const char* requested = std::getenv("AXIOM_WORKLOAD_D_INSERTIONS")) {
        const unsigned long long parsed = std::strtoull(requested, nullptr, 10);
        if (parsed != 0) insertions = static_cast<uint64_t>(parsed);
    }

    std::unique_ptr<std::atomic<uint8_t>[]> completed(
        new std::atomic<uint8_t>[insertions]);
    for (uint64_t i = 0; i < insertions; ++i)
        completed[i].store(0, std::memory_order_relaxed);

    std::atomic<uint64_t> next{0};
    // Count of the contiguous, successfully inserted prefix. This is the same
    // visibility contract as YCSB's AcknowledgedCounterGenerator.
    std::atomic<uint64_t> acknowledged{0};
    std::atomic<bool> stop{false};
    std::atomic<bool> failed{false};
    std::atomic<uint64_t> reads{0};
    std::mutex failure_mutex;
    std::string failure;

    axiom::Database db(config);
    auto fail = [&](std::string message) {
        bool expected = false;
        if (failed.compare_exchange_strong(expected, true,
                                           std::memory_order_acq_rel)) {
            std::lock_guard<std::mutex> lock(failure_mutex);
            failure = std::move(message);
        }
    };

    std::vector<std::thread> readers;
    readers.reserve(readers_count);
    for (size_t reader = 0; reader < readers_count; ++reader) {
        readers.emplace_back([&, reader] {
            std::mt19937_64 rng(0xd00d0000 + reader);
            while (!stop.load(std::memory_order_acquire) &&
                   !failed.load(std::memory_order_relaxed)) {
                const uint64_t count =
                    acknowledged.load(std::memory_order_acquire);
                if (count == 0) continue;
                // Half moving-hot-edge, half full acknowledged history. The
                // former magnifies D's latest-key behavior; the latter ensures
                // every completed L0 generation remains continuously covered.
                const uint64_t window = std::min<uint64_t>(count, 65536);
                const uint64_t offset = (rng() & 1)
                    ? rng() % window
                    : rng() % count;
                const uint64_t key_number = kKeyBase + count - 1 - offset;
                const auto key = MakeKey(key_number);
                std::vector<uint8_t> value;
                std::error_code ec;
                if (!db.Get(key.data(), key.size(), value, ec) || ec ||
                    !ValidValue(key_number, value)) {
                    // Claim the first failure before collecting diagnostics.  In
                    // particular, stop writers so the topology and memtable
                    // ownership below describe the failing instant rather than
                    // a later, healed flush boundary.
                    bool expected = false;
                    if (!failed.compare_exchange_strong(
                            expected, true, std::memory_order_acq_rel))
                        return;
                    std::ostringstream os;
                    os << "Get failed after acknowledgement: key=" << key_number
                       << " ack_count=" << count << " ec=" << ec.message()
                       << " value_bytes=" << value.size() << " probe={"
                       << db.DebugProbeKey(key.data(), key.size()) << "}";
                    std::vector<uint8_t> retry_value;
                    std::error_code retry_ec;
                    const bool retry = db.Get(key.data(), key.size(),
                                              retry_value, retry_ec);
                    os << " immediate_retry=" << retry
                       << " retry_ec=" << retry_ec.message()
                       << " retry_valid="
                       << (retry && ValidValue(key_number, retry_value))
                       << '\n' << db.DebugFailureSnapshot(key.data(), key.size());
                    {
                        std::lock_guard<std::mutex> lock(failure_mutex);
                        failure = os.str();
                    }
                    return;
                }
                reads.fetch_add(1, std::memory_order_relaxed);
            }
        });
    }

    std::vector<std::thread> writers;
    writers.reserve(writers_count);
    for (size_t writer = 0; writer < writers_count; ++writer) {
        writers.emplace_back([&] {
            while (!failed.load(std::memory_order_relaxed)) {
                const uint64_t index = next.fetch_add(1, std::memory_order_relaxed);
                if (index >= insertions) return;
                const uint64_t key_number = kKeyBase + index;
                const auto key = MakeKey(key_number);
                const auto value = MakeValue(key_number);
                if (std::error_code ec = db.Put(
                        key.data(), key.size(), value.data(), value.size())) {
                    fail("Put failed at index=" + std::to_string(index) +
                         ": " + ec.message());
                    return;
                }
                completed[index].store(1, std::memory_order_release);
                for (;;) {
                    uint64_t cursor =
                        acknowledged.load(std::memory_order_acquire);
                    if (cursor >= insertions ||
                        completed[cursor].load(std::memory_order_acquire) == 0)
                        break;
                    (void)acknowledged.compare_exchange_weak(
                        cursor, cursor + 1, std::memory_order_release,
                        std::memory_order_acquire);
                }
            }
        });
    }

    for (std::thread& writer : writers) writer.join();
    if (!failed.load(std::memory_order_relaxed) &&
        acknowledged.load(std::memory_order_acquire) != insertions) {
        fail("acknowledged prefix stopped at " +
             std::to_string(acknowledged.load(std::memory_order_relaxed)));
    }
    stop.store(true, std::memory_order_release);
    for (std::thread& reader : readers) reader.join();

    if (failed.load(std::memory_order_relaxed)) {
        std::lock_guard<std::mutex> lock(failure_mutex);
        std::cerr << failure << '\n';
        return 1;
    }
    if (reads.load(std::memory_order_relaxed) < 10000) {
        std::cerr << "insufficient latest-read coverage: "
                  << reads.load(std::memory_order_relaxed) << '\n';
        return 1;
    }

    // Exercise the failure-only introspection while the final topology is
    // live.  This catches lock-order regressions and ensures both structural
    // histories are actually connected to the database-level dump.
    const auto snapshot_key = MakeKey(kKeyBase + insertions - 1);
    const std::string snapshot =
        db.DebugFailureSnapshot(snapshot_key.data(), snapshot_key.size());
    if (snapshot.find("logical-tiers") == std::string::npos ||
        snapshot.find("database-flight") == std::string::npos ||
        snapshot.find("trl-flight") == std::string::npos ||
        snapshot.find("rawtrl=") == std::string::npos) {
        std::cerr << "failure snapshot is incomplete\n";
        return 1;
    }

    db.Shutdown();
    std::cout << "workload D visibility test passed: inserts=" << insertions
              << " reads=" << reads.load(std::memory_order_relaxed) << '\n';
    return 0;
}
