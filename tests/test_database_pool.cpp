#include "database.h"
#include <array>
#include <atomic>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <sys/wait.h>
#include <unistd.h>

namespace io = axiom::storage;
#define CHECK(x) do { if (!(x)) throw std::runtime_error(std::string("check failed: ") + #x + " line " + std::to_string(__LINE__)); } while (0)
constexpr uint64_t Count = 262144;
std::array<uint8_t, 8> Key(uint64_t n) {
    std::array<uint8_t, 8> key{};
    for (unsigned i = 0; i < 8; ++i) key[7-i] = n >> (8*i);
    return key;
}
std::array<uint8_t, 128> Value(uint64_t n, unsigned version) {
    std::array<uint8_t, 128> value{};
    for (unsigned i = 0; i < value.size(); ++i) value[i] = (n * 17 + i * 31 + version * 13) % 251;
    return value;
}
void Load(axiom::Database& db, unsigned version) {
    std::atomic<bool> failed{false};
    std::vector<std::thread> writers;
    for (unsigned thread = 0; thread < 4; ++thread) writers.emplace_back([&, thread] {
        for (uint64_t i = thread; i < Count; i += 4) {
            const uint64_t n = (i * 100003) % Count;
            const auto key = Key(n); const auto value = Value(n, version);
            if (db.Put(key.data(), key.size(), value.data(), value.size())) { failed = true; return; }
        }
    });
    for (auto& t : writers) t.join();
    CHECK(!failed.load());
    db.ForceFlush();
}
void Verify(axiom::Database& db, unsigned version) {
    for (uint64_t i = 0; i < 4096; ++i) {
        const uint64_t n = (i * 100003) % Count;
        const auto key = Key(n); const auto value = Value(n, version);
        std::vector<uint8_t> got; std::error_code ec;
        CHECK(db.Get(key.data(), key.size(), got, ec)); CHECK(!ec);
        CHECK(got.size() == value.size() && std::memcmp(got.data(), value.data(), value.size()) == 0);
    }
    uint64_t next = 0;
    while (next < Count) {
        const auto key = Key(next);
        std::vector<axiom::Database::ScanRecord> rows; std::error_code ec;
        CHECK(db.Scan(key.data(), key.size(), 1024, rows, ec)); CHECK(!ec); CHECK(!rows.empty());
        for (const auto& row : rows) {
            const auto expected_key = Key(next);
            const auto expected_value = Value(next, version);
            CHECK(row.key.size() == expected_key.size() && std::memcmp(row.key.data(), expected_key.data(), row.key.size()) == 0);
            CHECK(row.value.size() == expected_value.size() && std::memcmp(row.value.data(), expected_value.data(), row.value.size()) == 0);
            ++next;
        }
    }
    CHECK(next == Count);
}
int main(int argc, char** argv) {
    try {
        std::string pattern = (std::filesystem::temp_directory_path() /
                               "axiom-database-pool.XXXXXX").string();
        char* made = ::mkdtemp(pattern.data()); CHECK(made);
        const std::string temp = made, root = temp + "/logical", backing = temp + "/pool";
        axiom::DatabaseConfig config;
        config.data_directory = root;
        config.storage = {io::Backend::PrewrittenFile, backing};
        const bool parity = argc == 3 && std::string(argv[1]) == "--routing-fixture";
        const bool small_cache = argc == 2 && std::string(argv[1]) == "--small-cache";
        const bool rolling = argc == 2 && std::string(argv[1]) == "--rolling-bottom";
        if (small_cache) config.page_cache_bytes = 64u << 10;
        const bool directory = parity && std::string(argv[2]) == "directory";
        if (parity && !directory && std::string(argv[2]) != "file")
            throw std::invalid_argument("routing fixture backend must be directory or file");
        if (directory) config.storage = {};
        else if (argc == 3 && std::string(argv[1]) == "--formatted-raw")
            config.storage = {io::Backend::RawDevice, argv[2]};
        else { CHECK(argc == 1 || parity || small_cache || rolling); io::CreatePrewrittenFile(backing, 1024ull << 20); }
        config.size_tiered = true;
        config.rolling_bottom = rolling;
        config.num_memtables = 4; config.adaptive_memtable_shards = false;
        config.max_memtable_size = 256u << 10;
        config.max_adaptive_memtable_size = config.max_memtable_size;
        config.num_flush_threads = 4; config.num_flush_sort_threads = 4;
        config.num_compaction_threads = 4; config.merge_partitions = 2;
        config.k_l0 = 8; config.k_general = 8; config.l0_max_generations = 4;
        config.memtable_pipeline_budget_bytes = 32u << 20;
        config.resident_pipeline_budget_bytes = 96u << 20;
        // Match the accepted V36 benchmark's initial geometry and L0 policies.
        config.fused_l0_promotion = false; config.coalesced_l0_flush = false;
        config.trlmap_bit_space_power = 24; config.trlmap_lookahead_bits = 8;
        // Keep K fixed in this tiny storage fixture, as the established scan
        // tests do. Growing the global FPR contract at this scale can require
        // promoting a live value whose remaining witness width is zero; that
        // same guard also fires in directory mode (the explicit parity fixture
        // below retains that reproducer). It is not relaxed by this backend.
        config.trlmap_governor_fill_target = 0.0; config.trlmap_governor_fpr = 0.0;
        config.malloc_trim_interval_ms = 0;
        if (parity) {
            config.trlmap_governor_fill_target = 0.785;
            config.trlmap_governor_fpr = 0.05;
            std::cerr << "ROUTING_PARITY backend=" << (directory ? "directory" : "file")
                      << " records=" << Count << " writers=4 shards=4 memtable=262144"
                         " pipeline=33554432 resident=100663296 k_l0=8 k_general=8"
                         " l0gens=4 bsp=24 lookahead=8 fpr=0.05 fill=0.785"
                         " fused_l0=0 coalesced_l0=0 wal=1\n";
            { axiom::Database db(config); Load(db, 1); db.Shutdown(); }
            std::cout << "PASS routing parity fixture\n";
            if (directory) std::filesystem::remove_all(root);
            else std::filesystem::remove(backing);
            std::filesystem::remove(temp);
            return 0;
        }
        {
            axiom::Database db(config);
            if (small_cache) CHECK(db.GetPageCacheStats().slots == 16);
            Load(db, 1); Verify(db, 1);
            std::cout << "PASS pool database load/points/full scans\n";
            Load(db, 2); Verify(db, 2);
            if (small_cache) {
                const auto cache = db.GetPageCacheStats();
                CHECK(cache.hits > 0 && cache.resident <= 16);
            }
            std::cout << "PASS pool database updates/compaction\n";
            db.Shutdown();
            const auto stats = db.GetStorageStats();
            CHECK(stats.files > 0 && stats.allocated_bytes < stats.usable_bytes);
            CHECK(stats.peak_allocated_bytes >= stats.allocated_bytes);
            CHECK(stats.peak_allocated_bytes <= stats.usable_bytes);
            CHECK(stats.peak_occupied_bytes == stats.peak_allocated_bytes + stats.reserved_bytes);
            std::cout << "POOL files=" << stats.files << " logical=" << stats.logical_bytes
                      << " allocated=" << stats.allocated_bytes
                      << " peak_occupied=" << stats.peak_occupied_bytes
                      << " extent_map_bytes=" << stats.allocator_bytes << '\n';
        }
        CHECK(!std::filesystem::exists(root));
        {
            axiom::Database db(config); Verify(db, 2); db.Shutdown();
            std::cout << "PASS pool database reopen\n";
        }
        const pid_t child = ::fork(); CHECK(child >= 0);
        if (child == 0) {
            try { axiom::Database db(config); Load(db, 3); ::_exit(0); }
            catch (const std::exception& e) { std::cerr << "unclean-exit child: " << e.what() << '\n'; ::_exit(2); }
        }
        int status = 0; CHECK(::waitpid(child, &status, 0) == child); CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
        {
            axiom::Database db(config); Verify(db, 3); db.Shutdown();
            std::cout << "PASS pool database recovery after unclean exit\n";
        }
        CHECK(!std::filesystem::exists(root));
        if (config.storage.backend == io::Backend::PrewrittenFile) std::filesystem::remove(backing);
        std::filesystem::remove(temp);
    } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
