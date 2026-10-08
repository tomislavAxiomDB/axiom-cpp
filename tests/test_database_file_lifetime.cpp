#include "database.h"
#include "storage_io.h"

#include <array>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <unistd.h>

namespace axiom {
struct DatabaseFileLifetimeTestPeer {
    static bool Joined(Database& db) {
        return db.compaction_threads_.empty() && db.in_flight_compactions_.load() == 0;
    }
    static std::shared_ptr<const BucketMetadata> Pin(Database& db) {
        std::shared_lock<std::shared_mutex> lock(db.bucket_metadata_mutex_);
        for (const auto& [id, metadata] : db.bucket_metadata_)
            if (!metadata->sstable_ids.empty()) return metadata;
        throw std::runtime_error("no physical run to pin");
    }
    static bool Reused(Database& db, const BucketMetadata& old) {
        std::shared_lock<std::shared_mutex> lock(db.bucket_metadata_mutex_);
        const auto current = db.bucket_metadata_.find(static_cast<uint16_t>(old.bucket_number));
        return current != db.bucket_metadata_.end() && current->second->file_number != old.file_number;
    }
    static void ReadPage(Database& db, const BucketMetadata& metadata, void* buffer) {
        ssize_t bytes = 0;
        if (!db.ReadBucketPage(metadata, 0, buffer, &bytes, true) || bytes != 4096)
            throw std::runtime_error("pinned physical page became unreadable");
    }
};
} // namespace axiom

namespace {
using axiom::Database;
using Peer = axiom::DatabaseFileLifetimeTestPeer;
namespace io = axiom::storage;
namespace fs = axiom::storage::fs;
void Require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
axiom::DatabaseConfig Config(const std::filesystem::path& root, bool pool) {
    axiom::DatabaseConfig config;
    config.data_directory = (root / "data").string();
    config.disable_wal = true;
    config.size_tiered = config.rolling_bottom = true;
    config.num_memtables = 1;
    config.adaptive_memtable_shards = false;
    config.max_memtable_size = 256u << 10;
    config.memtable_pipeline_budget_bytes = 8u << 20;
    config.memtable_expected_entry_bytes = 128;
    config.max_immutable_memtable_sets = 2;
    config.delayed_write_bytes_per_sec = 0;
    config.num_flush_threads = config.num_flush_sort_threads = 1;
    config.num_compaction_threads = 1;
    config.merge_partitions = 2;
    config.k_l0 = config.k_general = 4;
    config.l0_max_generations = 2;
    config.trlmap_bit_space_power = 12;
    config.trlmap_lookahead_bits = 8;
    config.malloc_trim_interval_ms = 0;
    config.page_cache_bytes = 32u << 10;
    if (pool) {
        std::filesystem::create_directories(root);
        config.storage.backend = io::Backend::PrewrittenFile;
        config.storage.path = (root / "pool").string();
        io::CreatePrewrittenFile(config.storage.path, 128ull << 20);
    }
    return config;
}
std::string Key(unsigned key) {
    return std::string{static_cast<char>(key >> 8), static_cast<char>(key)};
}
void WriteGeneration(Database& db, unsigned generation) {
    for (unsigned key = 0; key < 64; ++key) {
        const auto bytes = Key(key);
        const std::string value(256, static_cast<char>(generation));
        const auto error = db.Put(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size(),
            reinterpret_cast<const uint8_t*>(value.data()), value.size());
        if (error) throw std::system_error(error);
    }
    db.ForceFlush();
}
void Verify(Database& db, unsigned generation) {
    for (unsigned key = 0; key < 64; ++key) {
        const auto bytes = Key(key);
        std::vector<uint8_t> value;
        std::error_code error;
        Require(db.Get(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size(), value, error) &&
                !error && value == std::vector<uint8_t>(256, static_cast<uint8_t>(generation)),
                "current reads confused old and reused routing IDs");
    }
}
void Check(const axiom::DatabaseConfig& config) {
    std::shared_ptr<const axiom::BucketMetadata> old;
    std::string old_path;
    {
        Database db(config);
        WriteGeneration(db, 0);
        old = Peer::Pin(db);
        old_path = old->get_sstable_path(0, config.data_directory);
        Require(old->physical_files && old->physical_view && old->file_number != 0,
                "published metadata lacks physical ownership");
        alignas(4096) std::array<uint8_t, 4096> first{}, repeated{};
        Peer::ReadPage(db, *old, first.data());
        bool reused = false;
        for (unsigned generation = 1; generation <= 24; ++generation) {
            WriteGeneration(db, generation);
            Verify(db, generation);
            reused |= Peer::Reused(db, *old);
            Peer::ReadPage(db, *old, repeated.data());
            Require(first == repeated, "old metadata read a replacement file");
        }
        // The old implementation waits forever here until the reader releases.
        // CTest's bound makes this a deterministic forward-progress regression.
        db.Shutdown();
        const auto concurrency = db.GetCompactionConcurrencyStats();
        // Close may leave durable maintenance for reopen. Every admitted
        // owner must still join while this physical reader remains pinned.
        Require(Peer::Joined(db) && concurrency.active == 0 && concurrency.active_range_workers == 0 &&
                    concurrency.visibility_transitions != 0,
                "held reader blocked compaction owner drain");
        Require(reused, "fixture did not recycle the pinned routing slot");
        Require(fs::exists(old_path) && db.GetObsoleteFileStats().bytes != 0,
                "obsolete physical data not retained/accounted for held reader");
        Peer::ReadPage(db, *old, repeated.data());
        Require(first == repeated, "shutdown invalidated held physical data");
        old.reset();
        Require(!fs::exists(old_path) && db.GetObsoleteFileStats().bytes == 0 &&
                db.GetObsoleteFileStats().reclamation_errors == 0,
                "last reader retained obsolete data or reclaimed the wrong files");
    }
    Database reopened(config);
    Verify(reopened, 24);
}
} // namespace

int main() {
    const auto root = std::filesystem::temp_directory_path() /
        ("axiom-database-lifetime-" + std::to_string(getpid()));
    try {
        Check(Config(root / "directory", false));
        Check(Config(root / "pool", true));
        std::cout << "PASS held physical readers: compaction, routing reuse, cache isolation, deletion, both backends\n";
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << " evidence=" << root << '\n';
        return 1;
    }
}
