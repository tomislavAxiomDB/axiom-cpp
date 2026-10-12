#include "database.h"
#include "file_number_allocator.h"
#include "physical_run_files.h"
#include "storage_io.h"

#include <array>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>
#include <fcntl.h>
#include <unistd.h>

namespace {
namespace io = axiom::storage;
namespace fs = axiom::storage::fs;
using Path = std::filesystem::path;
using axiom::Database;
void Require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}
const uint8_t* Bytes(const std::string& value) {
    return reinterpret_cast<const uint8_t*>(value.data());
}
axiom::DatabaseConfig Config(const Path& root, bool pool) {
    axiom::DatabaseConfig config;
    config.data_directory = (root / "data").string();
    config.disable_wal = true;
    config.size_tiered = config.rolling_bottom = true;
    config.num_memtables = 1;
    config.adaptive_memtable_shards = false;
    config.max_memtable_size = 256u << 10;
    config.memtable_pipeline_budget_bytes = 8u << 20;
    config.memtable_expected_entry_bytes = 64;
    config.max_immutable_memtable_sets = 2;
    config.delayed_write_bytes_per_sec = 0;
    config.num_flush_threads = config.num_flush_sort_threads = 1;
    config.num_compaction_threads = 1;
    config.merge_partitions = 2;
    config.k_l0 = config.k_general = 16;
    config.l0_max_generations = 4;
    config.trlmap_bit_space_power = 12;
    config.trlmap_lookahead_bits = 8;
    config.malloc_trim_interval_ms = 0;
    if (pool) {
        std::filesystem::create_directories(root);
        config.storage.backend = io::Backend::PrewrittenFile;
        config.storage.path = (root / "pool").string();
        io::CreatePrewrittenFile(config.storage.path, 128ull << 20);
    }
    return config;
}
template<class Function>
void Files(const axiom::DatabaseConfig& config, Function function) {
    io::Mount mount(config.data_directory, config.storage);
    function();
    mount.sync();
}
void Put(Database& db, const std::string& key, const std::string& value) {
    const auto error = db.Put(Bytes(key), key.size(), Bytes(value), value.size());
    if (error) throw std::system_error(error);
}
void Check(Database& db, const std::string& key, const std::string& expected) {
    std::vector<uint8_t> value;
    std::error_code error;
    Require(db.Get(Bytes(key), key.size(), value, error) && !error &&
            std::string(value.begin(), value.end()) == expected, "read mismatch: " + key);
}
std::vector<axiom::RunMarkerIdentity> Markers(const std::string& directory) {
    std::vector<axiom::RunMarkerIdentity> result;
    for (const auto& entry : fs::directory_iterator(directory))
        if (const auto marker = axiom::ParseRunMarker(entry.path().filename().string()))
            result.push_back(*marker);
    return result;
}
void Copy(const std::string& source, const std::string& destination) {
    io::ifstream input(source, std::ios::binary);
    io::ofstream output(destination, std::ios::binary);
    Require(bool(input) && bool(output), "open copy fixture");
    std::array<char, 65536> buffer{};
    while (input) {
        input.read(buffer.data(), buffer.size());
        output.write(buffer.data(), input.gcount());
    }
    Require(input.eof() && bool(output), "copy fixture failed");
}
std::string Witness(const std::string& sstable) {
    return sstable.substr(0, sstable.size() - 4) + ".trl";
}

void MigrationAndOrphans(const axiom::DatabaseConfig& config) {
    {
        Database db(config);
        Put(db, "legacy", "before migration");
        db.ForceFlush();
    }
    // Construct the actual legacy on-disk layout, including a v4 run image,
    // then open it through the production Database startup path.
    Files(config, [&] {
        const auto markers = Markers(config.data_directory);
        Require(markers.size() == 1 && markers[0].file_number != 0, "single-run fixture");
        const auto marker = markers[0];
        const std::string bucket = "bucket-" + std::to_string(marker.bucket);
        axiom::BucketMetadata metadata;
        Require(!metadata.load_from_disk(config.data_directory, bucket), "load migration metadata");
        for (const uint64_t id : metadata.sstable_ids) {
            const auto modern = axiom::SstablePath(config.data_directory, bucket, id, metadata.file_number);
            const auto legacy = axiom::SstablePath(config.data_directory, bucket, id);
            fs::rename(modern, legacy);
            fs::rename(Witness(modern), Witness(legacy));
        }
        metadata.file_number = 0;
        Require(!metadata.save_runmeta_atomic(config.data_directory), "save legacy metadata");
        fs::rename(Path(config.data_directory) / axiom::RunMarkerName(marker.bucket, marker.min_seq,
                       marker.max_seq, marker.file_number),
                   Path(config.data_directory) / axiom::RunMarkerName(marker.bucket, marker.min_seq,
                       marker.max_seq));
        fs::remove(Path(config.data_directory) / axiom::FileNumberAllocator::kStateFile);
    });
    {
        Database db(config);
        Check(db, "legacy", "before migration");
        Put(db, "modern", "after migration");
        db.ForceFlush();
        Check(db, "legacy", "before migration");
        Check(db, "modern", "after migration");
    }
    std::vector<std::string> obsolete, live;
    Files(config, [&] {
        bool saw_modern = false;
        for (const auto marker : Markers(config.data_directory)) {
            if (marker.file_number == 0) continue;
            saw_modern = true;
            const std::string bucket = "bucket-" + std::to_string(marker.bucket);
            axiom::BucketMetadata metadata;
            Require(!metadata.load_from_disk(config.data_directory, bucket), "load modern metadata");
            Require(metadata.file_number == marker.file_number, "marker identity differs from metadata");
            for (const uint64_t id : metadata.sstable_ids) {
                const auto current = axiom::SstablePath(config.data_directory, bucket, id, marker.file_number);
                live.push_back(current);
                // Both an obsolete modern incarnation and an old legacy name
                // occupy the SAME routing ID and SST ID. Replay must reject
                // both before their duplicate witnesses reach the live map.
                for (const uint64_t number : {uint64_t{0}, marker.file_number + 100}) {
                    const auto stale = axiom::SstablePath(config.data_directory, bucket, id, number);
                    Copy(current, stale);
                    Copy(Witness(current), Witness(stale));
                    obsolete.push_back(stale);
                    obsolete.push_back(Witness(stale));
                }
            }
        }
        // Shutdown may compact the legacy input into a modern replacement.
        // Both original and new values must survive that migration as well.
        Require(saw_modern && !live.empty(), "modern replacement fixture missing");
    });
    {
        Database db(config);
        Check(db, "legacy", "before migration");
        Check(db, "modern", "after migration");
        for (const auto& path : obsolete) Require(!fs::exists(path), "obsolete physical file replayed");
        for (const auto& path : live) Require(fs::exists(path), "live physical file reclaimed");
    }
}

void MissingCounter(const axiom::DatabaseConfig& config, bool range_only) {
    {
        Database db(config);
        if (range_only) Require(db.DeleteRange("a", "z").ok(), "range-only write");
        else Put(db, "key", "value");
        db.ForceFlush();
    }
    const auto state = Path(config.data_directory) / axiom::FileNumberAllocator::kStateFile;
    std::vector<std::string> original_files;
    Files(config, [&] {
        const auto markers = Markers(config.data_directory);
        Require(!markers.empty() && markers[0].file_number != 0, "missing modern run marker");
        for (const auto& entry : fs::directory_iterator(config.data_directory)) {
            if (range_only) Require(entry.path().extension() != ".sst", "range-only fixture has points");
            original_files.push_back(entry.path().string());
        }
        fs::rename(state, state.string() + ".saved");
    });
    bool refused = false;
    try { Database db(config); }
    catch (const std::system_error& error) {
        refused = error.code() == std::errc::illegal_byte_sequence;
    }
    Require(refused, "missing counter accepted modern files");
    Files(config, [&] {
        fs::rename(state.string() + ".saved", state);
        for (const auto& file : original_files)
            Require(fs::exists(file), "failed startup destroyed recovery authority");
    });
    Database reopened(config);
    if (!range_only) Check(reopened, "key", "value");
    else {
        std::vector<uint8_t> value;
        uint64_t sequence = Database::kNoRecordSequence;
        std::error_code error;
        Require(!reopened.GetWithSeq(Bytes("m"), 1, value, sequence, error) && !error &&
                sequence != Database::kNoRecordSequence, "range-only identity did not survive reopen");
    }
}
} // namespace

int main() {
    const auto root = std::filesystem::temp_directory_path() /
        ("axiom-database-files-" + std::to_string(getpid()));
    try {
        for (bool pool : {false, true}) {
            const auto backend = root / (pool ? "pool" : "directory");
            MigrationAndOrphans(Config(backend / "migration", pool));
            MissingCounter(Config(backend / "point-counter", pool), false);
            MissingCounter(Config(backend / "range-counter", pool), true);
        }
        std::cout << "PASS physical identities: legacy migration, orphan replay, point/range counter refusal, both backends\n";
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << " evidence=" << root << '\n';
        return 1;
    }
}
