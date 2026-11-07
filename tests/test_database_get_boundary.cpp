// Exercise the production point-read scanner over real flushed SST bytes.
// A chunk's continuation extent can finish a record, not start another one.
#include "database.h"
#include "record_page.h"
#include "trl_map.h"
#include <algorithm>
#include <atomic>
#include <csignal>
#include <cstring>
#include <filesystem>
#include <future>
#include <iostream>
#include <map>
#include <stdexcept>
#include <thread>
#include <vector>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

namespace axiom {
struct GetBoundaryTestPeer {
    static std::unique_lock<std::shared_mutex> HoldMetadata(Database& db) {
        return std::unique_lock<std::shared_mutex>(db.bucket_metadata_mutex_);
    }
    static bool NoPointRoute(Database& db, Slice key) {
        return db.trlmap_authoritative_ && db.trl_map_->Get(
            reinterpret_cast<const uint8_t*>(key.data()), key.size()).empty();
    }
    static uint16_t Newest(Database& db) {
        std::shared_lock<std::shared_mutex> lock(db.bucket_metadata_mutex_);
        uint16_t result = UINT16_MAX;
        uint64_t sequence = 0;
        for (const auto& entry : db.bucket_metadata_) {
            const auto range = db.bucket_id_allocator_->GetRunSeqRange(entry.first);
            if (range && (result == UINT16_MAX || range->second > sequence)) {
                result = entry.first; sequence = range->second;
            }
        }
        if (result == UINT16_MAX) throw std::runtime_error("no flushed run");
        return result;
    }
    static void Extent(Database& db, uint16_t bucket, uint64_t readable,
                       bool persist) {
        std::unique_lock<std::shared_mutex> lifetime(db.routed_resolver_lifetime_mutex_);
        Database::MetadataWriteGuard lock(db);
        BucketMetadata image = *db.bucket_metadata_.at(bucket);
        if (image.num_pages() != 3 || image.chunks.size() != 3 ||
            image.chunks[0].start_page_index != 0 || image.chunks[0].end_page_index != 1 ||
            !image.is_page_valid(0) || !image.is_page_valid(1) || !image.is_page_valid(2))
            throw std::runtime_error("unexpected three-page fixture geometry");
        // Flush metadata uses the legacy zero limit; progressive compaction
        // publishes this bounded continuation extent for the same page layout.
        image.chunks[0].readable_end_page_index = readable;
        if (persist) {
            const auto error = image.save_runmeta_atomic(db.config_.data_directory);
            if (error) throw std::system_error(error, "persist test extent");
        }
        db.PublishBucketMetadataLocked(bucket, std::move(image));
    }
    static void CheckCandidate(Database& db, uint16_t bucket,
                               const std::vector<uint8_t>& key) {
        std::shared_lock<std::shared_mutex> lock(db.bucket_metadata_mutex_);
        const auto& m = *db.bucket_metadata_.at(bucket);
        if (m.find_candidate_page(key) != 0 || m.fence_page_limit(0) != 1)
            throw std::runtime_error("unexpected candidate fence");
    }
    static bool LeasesReleased(Database& db) {
        std::shared_lock<std::shared_mutex> lock(db.bucket_metadata_mutex_);
        for (const auto& entry : db.bucket_metadata_)
            if (db.bucket_reader_refs_[entry.first].load(std::memory_order_acquire)) return false;
        return true;
    }
    static void CheckExtent(Database& db, uint16_t bucket, uint64_t readable) {
        std::shared_lock<std::shared_mutex> lock(db.bucket_metadata_mutex_);
        const auto& image = *db.bucket_metadata_.at(bucket);
        if (image.fence_page_limit(0) != 1 ||
            image.chunks[0].readable_end_page_index != readable ||
            image.readable_page_limit(0) != readable)
            throw std::runtime_error("reopened candidate extent mismatch");
    }
};
}

namespace {
using Bytes = std::vector<uint8_t>;
using Model = std::map<Bytes, Bytes>;
void Require(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}
Bytes Key(size_t size, uint8_t group, uint8_t ordinal) {
    Bytes key(size, 0); key[0] = 4; key[30] = group; key.back() = ordinal; return key;
}
Bytes missing_key = Key(47, 0x10, 1);
const Bytes& Missing() { return missing_key; }
axiom::DatabaseConfig Config(const std::string& path, bool routed) {
    axiom::DatabaseConfig c;
    c.data_directory = path; c.disable_wal = true;
    c.size_tiered = true; c.fixed_run_size = true;
    c.align_small_records = false; c.chunk_num_pages = 1;
    c.k_l0 = 16; c.k_general = 16; c.l0_max_generations = 16;
    c.num_memtables = 1; c.adaptive_memtable_shards = false;
    c.max_memtable_size = 256u << 10; c.memtable_pipeline_budget_bytes = 8u << 20;
    c.memtable_expected_entry_bytes = 64; c.max_immutable_memtable_sets = 2;
    c.flush_backlog_slowdown_sets = 1; c.flush_backlog_stop_sets = 2;
    c.delayed_write_bytes_per_sec = 0;
    c.num_flush_threads = 1; c.num_flush_sort_threads = 1;
    c.num_compaction_threads = 1; c.merge_partitions = 1;
    c.trlmap_bit_space_power = 12; c.trlmap_lookahead_bits = 8;
    c.malloc_trim_interval_ms = 0; c.page_cache_bytes = 0;
    c.trlmap_routed_reads = routed;
    return c;
}
void Put(axiom::Database& db, Model& model, const Bytes& key, const Bytes& value) {
    const auto error = db.Put(key.data(), key.size(), value.data(), value.size());
    if (error) throw std::system_error(error, "test Put");
    model[key] = value;
}
uint16_t Seed(axiom::Database& db, Model& model) {
    // The first large value crosses the checksummed page boundary. The
    // following records populate the next two pages; Extent and CheckCandidate
    // verify the fence geometry instead of relying on pre-checksum offsets.
    Put(db, model, Key(47, 0x10, 0), Bytes(4042, 0xa1));
    for (unsigned i = 0; i < 49; ++i)
        Put(db, model, Key(65, 0x20, static_cast<uint8_t>(i)), Bytes(16, static_cast<uint8_t>(i + 1)));
    Put(db, model, Key(47, 0x30, 0), Bytes(16, 0xe3));
    // Give the final page another genuine record start and retain three chunks.
    Put(db, model, Key(47, 0x40, 0), Bytes(16, 0xf4));
    db.ForceFlush();
    return axiom::GetBoundaryTestPeer::Newest(db);
}
Bytes FindFalseCandidate(const std::string& path) {
    // Select a genuine fingerprint collision, without adding phantom routes
    // that would violate compaction's exact source-population accounting.
    // Every candidate remains ordered between the first47-byte key and the
    //65-byte group, preserving the physical scanner geometry.
    axiom::Database db(Config(path, true)); Model model;
    const auto bucket = Seed(db, model);
    for (uint64_t ordinal = 1; ordinal <= 1'000'000; ++ordinal) {
        auto key = Key(47, 0x10, 0);
        for (unsigned n = 0; n < 8; ++n)
            key[key.size() - 1 - n] = static_cast<uint8_t>(ordinal >> (8 * n));
        const auto candidates = db.GetTRLMap()->Get(key.data(), key.size());
        if (std::find(candidates.begin(), candidates.end(), bucket) != candidates.end()) {
            axiom::GetBoundaryTestPeer::CheckCandidate(db, bucket, key);
            Require(model.find(key) == model.end(), "collision key unexpectedly stored");
            std::cout << "deterministic collision ordinal=" << ordinal << '\n';
            return key;
        }
    }
    throw std::runtime_error("bounded genuine-collision search exhausted");
}
void Check(axiom::Database& db, const Bytes& key, const Bytes* expected) {
    Bytes actual; std::error_code error;
    const bool found = db.Get(key.data(), key.size(), actual, error);
    Require(!error, "Get returned error");
    Require(found == (expected != nullptr), "Get presence mismatch");
    if (expected) Require(actual == *expected, "Get value mismatch");
}
void ProbeFalseCandidate(axiom::Database& db, uint16_t bucket, bool routed,
                         const Bytes* expected) {
    const auto key = Missing();
    axiom::GetBoundaryTestPeer::CheckCandidate(db, bucket, key);
    // Require the genuine collision selected from the same seeded geometry;
    // never mutate routing independently of the records in the database.
    if (routed) {
        const auto candidates = db.GetTRLMap()->Get(key.data(), key.size());
        Require(std::find(candidates.begin(), candidates.end(), bucket) != candidates.end(),
                "selected fingerprint collision changed");
    }
    Check(db, key, expected);
    Require(axiom::GetBoundaryTestPeer::LeasesReleased(db), "candidate lease retained");
}
void RunCase(const std::string& path, bool routed, bool fallback) {
    const auto config = Config(path, routed);
    Model model; Bytes older_value{0x19, 0x28, 0x37};
    uint16_t bucket;
    {
        axiom::Database db(config);
        if (fallback) { Put(db, model, Missing(), older_value); db.ForceFlush(); }
        bucket = Seed(db, model);
        axiom::GetBoundaryTestPeer::Extent(db, bucket, 2, true);
        ProbeFalseCandidate(db, bucket, routed, fallback ? &older_value : nullptr);
        // The final eligible page must stay searchable, and the first large
        // value must finish on its continuation page.
        for (const auto& entry : model) Check(db, entry.first, &entry.second);
        std::atomic<bool> failed{false};
        std::vector<std::thread> readers;
        for (unsigned i = 0; i < 8; ++i) readers.emplace_back([&] {
            try {
                for (unsigned n = 0; n < 32; ++n) {
                    Check(db, Missing(), fallback ? &older_value : nullptr);
                    const auto key = Key(65, 0x20, 0);
                    Check(db, key, &model.at(key));
                }
            } catch (...) { failed.store(true); }
        });
        for (auto& reader : readers) reader.join();
        Require(!failed.load(), "concurrent point-read mismatch");
        Require(axiom::GetBoundaryTestPeer::LeasesReleased(db), "reader lease retained");
        // Legacy0 means run-wide continuation extent; it must remain valid.
        axiom::GetBoundaryTestPeer::Extent(db, bucket, 0, false);
        ProbeFalseCandidate(db, bucket, routed, fallback ? &older_value : nullptr);
        axiom::GetBoundaryTestPeer::Extent(db, bucket, 2, true);
    }
    {
        axiom::Database reopened(config);
        // Check the recovered durable extent without replacing it: replay or
        // shutdown metadata policy must not turn this into legacy coverage.
        axiom::GetBoundaryTestPeer::CheckExtent(reopened, bucket, 2);
        ProbeFalseCandidate(reopened, bucket, routed, fallback ? &older_value : nullptr);
        for (const auto& entry : model) Check(reopened, entry.first, &entry.second);
    }
    std::cout << "get-boundary case passed routed=" << routed << " fallback=" << fallback << '\n';
}
void CheckIncompleteRecord(const std::string& path) {
    // A matching record with a missing continuation must report corruption
    // and release its partial output and leases. Start the isolated process
    // before opening a database or creating worker threads.
    const pid_t child = ::fork();
    Require(child >= 0, "fork failed");
    if (!child) {
        const rlimit no_core{0, 0}; (void)::setrlimit(RLIMIT_CORE, &no_core);
        try {
            axiom::Database db(Config(path, false)); Model model;
            const auto bucket = Seed(db, model);
            // The checksum trailer reduced page payload. The old 65-byte
            // target now starts on page 1 and does not need chunk 0's
            // continuation. Use the first large value, which crosses the
            // checksummed page boundary even with the shortest typed header.
            const auto key = Key(47, 0x10, 0);
            axiom::EncodedRecordHeader header;
            Require(header.Encode(axiom::kTypedRecordFormat, 0, key.size(), model.at(key).size(),
                                  0, axiom::RecordType::kPut), "encode boundary fixture");
            Require(2 + header.key_length_bytes + key.size() + header.metadata_bytes +
                        model.at(key).size() > axiom::kChecksummedPageEnd,
                    "fixture record no longer crosses the checksummed page");
            axiom::GetBoundaryTestPeer::CheckCandidate(db, bucket, key);
            axiom::GetBoundaryTestPeer::Extent(db, bucket, 1, false);
            Bytes actual{0xff};
            std::error_code error;
            Require(!db.Get(key.data(), key.size(), actual, error) &&
                        error == std::errc::illegal_byte_sequence && actual.empty(),
                    "incomplete matching Get did not clear output and report EILSEQ");
            Require(axiom::GetBoundaryTestPeer::LeasesReleased(db),
                    "incomplete matching Get retained a candidate lease");
            uint64_t sequence = 42;
            actual = {0xff};
            error.clear();
            Require(!db.GetWithSeq(key.data(), key.size(), actual, sequence, error) &&
                        error == std::errc::illegal_byte_sequence && actual.empty() &&
                        sequence == axiom::Database::kNoRecordSequence,
                    "incomplete matching GetWithSeq exposed a partial value or sequence");
            Require(axiom::GetBoundaryTestPeer::LeasesReleased(db),
                    "incomplete matching GetWithSeq retained a candidate lease");
            axiom::GetBoundaryTestPeer::Extent(db, bucket, 2, false);
            Check(db, key, &model.at(key));
        } catch (const std::exception& error) {
            std::cerr << "incomplete-record child: " << error.what() << '\n';
            ::_exit(2);
        } catch (...) { ::_exit(2); }
        ::_exit(0);
    }
    int status = 0;
    Require(::waitpid(child, &status, 0) == child, "waitpid failed");
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
        std::cerr << "incomplete-record child wait status=" << status << '\n';
    Require(WIFEXITED(status) && WEXITSTATUS(status) == 0,
            "incomplete matching record did not report corruption without aborting");
    std::cout << "incomplete matching-record check passed\n";
}
void CheckNegativeMetadataIndependence(const std::string& path) {
    const auto config = Config(path, true);
    std::string missing;
    uint64_t deletion = axiom::Database::kNoRecordSequence;
    {
        axiom::Database db(config);
        Model model;
        Seed(db, model);
        for (unsigned n = 0; n < 10000; ++n) {
            auto candidate = std::string("absent/") + std::to_string(n);
            if (axiom::GetBoundaryTestPeer::NoPointRoute(db, candidate)) {
                missing = std::move(candidate); break;
            }
        }
        Require(!missing.empty(), "no negative route in fixture");
        // The snapshot is captured before holding metadata. Prove that an
        // unrelated publisher cannot stall a negative point read on this lock.
        const auto snapshot = db.GetSnapshot();
        auto held = axiom::GetBoundaryTestPeer::HoldMetadata(db);
        auto read = std::async(std::launch::async, [&] {
            Bytes value; uint64_t sequence;
            const auto status = db.GetWithSeq({snapshot}, missing, &value, &sequence);
            return status.IsNotFound() && value.empty() && sequence == axiom::Database::kNoRecordSequence;
        });
        const bool independent = read.wait_for(std::chrono::seconds(2)) == std::future_status::ready;
        held.unlock(); // Also drain the deliberately blocked negative control.
        Require(read.get(), "negative route returned a record");
        Require(independent, "negative route waited for unrelated metadata ownership");

        // Exercise actual disk Get, MultiGet and scan setup, not only the
        // resolver helper. Holding a publisher must leave the complete old
        // immutable view usable while each reader acquires physical leases.
        held = axiom::GetBoundaryTestPeer::HoldMetadata(db);
        auto disk_reads = std::async(std::launch::async, [&] {
            const auto& first = *model.begin();
            const axiom::Slice key(first.first.data(), first.first.size());
            Bytes value; uint64_t sequence;
            Require(db.GetWithSeq({snapshot}, key, &value, &sequence).ok() && value == first.second,
                    "held publisher changed disk point read");
            const axiom::Slice keys[] = {key, missing, key};
            Bytes values[3]; axiom::Status statuses[3];
            Require(db.MultiGet({snapshot}, keys, 3, values, statuses).ok(), "held publisher batch failed");
            Require(statuses[0].ok() && statuses[1].IsNotFound() && statuses[2].ok() &&
                    values[0] == first.second && values[1].empty() && values[2] == first.second,
                    "held publisher batch changed results or order");
            axiom::Database::ScanBuffer rows;
            Require(db.Scan({snapshot}, {}, model.size() + 1, &rows).ok(), "held publisher scan failed");
            Require(rows.entries.size() == model.size(), "held publisher scan count changed");
            size_t n = 0;
            for (const auto& expected : model) {
                Require(rows.entries[n].key_len == expected.first.size() &&
                        rows.entries[n].value_len == expected.second.size() &&
                        std::memcmp(rows.Key(n), expected.first.data(), expected.first.size()) == 0 &&
                        std::memcmp(rows.Value(n), expected.second.data(), expected.second.size()) == 0,
                        "held publisher scan bytes changed");
                ++n;
            }
        });
        const bool disk_independent = disk_reads.wait_for(std::chrono::seconds(2)) == std::future_status::ready;
        held.unlock(); disk_reads.get();
        Require(disk_independent, "disk point/batch/scan waited for unrelated metadata ownership");

        const auto limit = missing + char(0xff);
        Require(db.DeleteRange({}, missing, limit).ok(), "delete missing-key range");
        db.ForceFlush();
        Require(axiom::GetBoundaryTestPeer::NoPointRoute(db, missing), "range created a point route");
        Bytes value;
        Require(db.GetWithSeq({}, missing, &value, &deletion).IsNotFound() &&
                    deletion != axiom::Database::kNoRecordSequence, "negative route skipped a disk range tombstone");
        uint64_t old_sequence;
        Require(db.GetWithSeq({snapshot}, missing, &value, &old_sequence).IsNotFound() &&
                    old_sequence == axiom::Database::kNoRecordSequence, "range leaked across snapshot boundary");
    }
    {
        axiom::Database reopened(config);
        Bytes value; uint64_t sequence;
        Require(reopened.GetWithSeq({}, missing, &value, &sequence).IsNotFound() &&
                    sequence == deletion, "recovery lost negative-route range visibility");
    }
    std::cout << "negative point route avoids unrelated metadata ownership\n";
}
}
int main(int argc, char** argv) {
    char pattern[] = "/tmp/axiom-get-boundary-XXXXXX";
    const char* created = ::mkdtemp(pattern);
    if (!created) return 2;
    const std::filesystem::path directory(created);
    struct Cleanup {
        std::filesystem::path path;
        ~Cleanup() { std::error_code error; std::filesystem::remove_all(path, error); }
    } cleanup{directory};
    try {
        if (argc == 2 && std::string(argv[1]) == "--incomplete-record")
            CheckIncompleteRecord((directory / "incomplete").string());
        else {
            Require(argc == 1, "unknown test option");
            missing_key = FindFalseCandidate((directory / "collision").string());
            for (bool routed : {false, true}) for (bool fallback : {false, true})
                RunCase((directory / (std::to_string(routed) + std::to_string(fallback))).string(), routed, fallback);
            CheckNegativeMetadataIndependence((directory / "negative").string());
        }
        std::cout << "database Get record-start boundary tests passed\n"; return 0;
    } catch (const std::exception& error) {
        std::cerr << "get-boundary test: " << error.what() << '\n'; return 1;
    }
}
