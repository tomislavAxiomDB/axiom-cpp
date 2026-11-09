#include "axiom/db.h"
#include "column_family_registry.h"
#include "db_options.h"
#include "record_page.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <stdexcept>
#include <sys/stat.h>
#include <unistd.h>

namespace axiom {
struct ShutdownTestPeer {
    static Database& Native(DB& db) { return *db.NativeForTesting(); }
};
struct DatabaseSnapshotTestPeer {
    struct Pause {
        Database& db;
        std::unique_lock<std::mutex> manual;
        explicit Pause(Database& owner) : db(owner), manual(db.manual_compaction_mutex_) {
            {
                std::lock_guard<std::mutex> claim(db.compacting_mutex_);
                if (db.manual_compaction_active_.exchange(true, std::memory_order_acq_rel))
                    throw std::runtime_error("another manual compaction owner");
            }
            try {
                std::unique_lock<std::mutex> wait(db.compaction_cv_mutex_);
                if (!db.compaction_cv_.wait_for(wait, std::chrono::seconds(10), [&] {
                    return db.in_flight_compactions_.load(std::memory_order_acquire) == 0 &&
                           db.active_compaction_work_.load(std::memory_order_acquire) == 0;
                })) throw std::runtime_error("compaction owners did not drain");
            } catch (...) { Resume(); throw; }
        }
        void Resume() noexcept {
            db.manual_compaction_active_.store(false, std::memory_order_release);
            db.compaction_cv_.notify_all(); db.flush_backlog_cv_.notify_all();
        }
        ~Pause() { Resume(); }
    };
    using Owners = std::map<uint16_t, long>;
    static Owners Capture(Database& database) {
        Owners owners;
        std::shared_lock<std::shared_mutex> lock(database.bucket_metadata_mutex_);
        for (const auto& [bucket, metadata] : database.bucket_metadata_)
            owners.emplace(bucket, metadata.use_count());
        return owners;
    }
    static bool Released(Database& database, const Owners& owners) {
        for (const auto& references : database.bucket_reader_refs_)
            if (references.load() != 0) return false;
        for (auto& shard : database.fd_cache_->shards) {
            std::lock_guard<std::mutex> lock(shard.mu);
            for (const auto& [key, entry] : shard.map) {
                (void)key;
                if (entry->refs != 0) return false;
            }
        }
        return Capture(database) == owners;
    }
};
} // namespace axiom

namespace {
namespace fs = std::filesystem;
using namespace axiom;
void Require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}
void Ok(const Status& status) { Require(status.ok(), status.ToString()); }
struct ReadFailure {
    dev_t device;
    ino_t inode;
    std::atomic<size_t> calls{0};
};
std::atomic<ReadFailure*> read_failure{nullptr};
struct ArmFailure {
    explicit ArmFailure(ReadFailure& failure) { read_failure.store(&failure); }
    ~ArmFailure() { read_failure.store(nullptr); }
};
Options Fixture() {
    // Small correctness fixture only; production options remain unchanged.
    Options options;
    options.disable_wal = true;
    options.memory_budget_bytes = 8u << 20;
    options.memtable_shards = 1;
    options.adaptive_memtable_shards = false;
    options.memtable_bytes = 256u << 10;
    options.flush_threads = 1;
    options.compaction_threads = 2;
    options.merge_partitions = 1;
    options.k_l0 = 2;
    options.k_general = 2;
    options.routing_bits = 12;
    return options;
}
std::vector<uint8_t> Read(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    Require(bool(input), "read fixture " + path.string());
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}
void Write(const fs::path& path, const std::vector<uint8_t>& bytes) {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    output.close();
    Require(bool(output), "write fixture " + path.string());
}
fs::path OnlySst(const fs::path& directory) {
    fs::path result;
    for (const auto& entry : fs::directory_iterator(directory)) {
        if (entry.path().extension() != ".sst") continue;
        Require(result.empty(), "fixture contains more than one SST");
        result = entry.path();
    }
    Require(!result.empty(), "fixture has no SST");
    return result;
}
struct SstDamage {
    fs::path path;
    fs::path hidden;
    std::vector<uint8_t> original;
    bool changed = false;
    explicit SstDamage(const fs::path& directory)
        : path(OnlySst(directory)), hidden(path.string() + ".missing"), original(Read(path)) {}
    void Restore() {
        if (!changed) return;
        if (fs::exists(hidden)) fs::rename(hidden, path);
        else Write(path, original);
        changed = false;
    }
    ~SstDamage() {
        try { Restore(); }
        catch (const std::exception& error) { std::cerr << "fixture restore failed: " << error.what() << '\n'; }
    }
};
std::vector<uint8_t> DamageRecord(const std::vector<uint8_t>& original, unsigned mode) {
    Require(original.size() >= kRecordPageBytes && VerifyRecordPage(original.data(), kChecksummedPageFormat),
            "fixture page is not checksummed");
    const size_t start = RecordPageOffset(original.data(), kTypedRecordFormat);
    const auto [length, length_bytes] = DecodeVarint64(original.data() + start, 10);
    Require(length_bytes && length > 0 && length < 100, "fixture key length");
    const size_t tag = start + length_bytes + static_cast<size_t>(length - 1);
    const auto [tag_value, tag_bytes] = DecodeVarint64(original.data() + tag, 10);
    Require(tag_bytes == 1 && (tag_value & 7) == 1, "fixture first record is not a small Put");
    const auto [value_length, value_bytes] = DecodeVarint64(original.data() + tag + tag_bytes, 10);
    Require(value_length > 0 && value_bytes == 1, "fixture value length");
    auto damaged = original;
    if (mode == 0) damaged[tag] = 0; // invalid record kind, valid page checksum
    if (mode == 1) damaged[tag] = static_cast<uint8_t>((tag_value & ~uint64_t{7}) | 2u); // Delete with a value
    if (mode == 2) Require(EncodeVarint64(damaged.data() + start, 10, uint64_t{UINT32_MAX} + 2) != 0, "overflow fixture");
    if (mode == 3) std::fill_n(damaged.data() + start, 10, uint8_t{0x80});
    if (mode == 4) WriteRecordPageHeader(damaged.data(), 1, false);
    if (mode == 5) Require(EncodeVarint64(damaged.data() + tag + tag_bytes, 10,
        uint64_t{original.size()} + 4096) != 0, "tail fixture");
    FinalizeRecordPage(damaged.data());
    Require(VerifyRecordPage(damaged.data(), kChecksummedPageFormat), "damaged record checksum invalid");
    return damaged;
}
void NoSnapshots(DB& database) {
    uint64_t count = UINT64_MAX;
    Require(database.GetIntProperty("axiom.num-snapshots", &count) && count == 0,
            "failed public read retained its snapshot");
}
void CorruptReads(DB* database) {
    std::vector<uint8_t> value{99};
    Require(database->Get({}, "anchor", &value).IsCorruption() && value.empty(),
            "Get did not clear and report malformed record");
    uint64_t sequence = 42;
    value = {99};
    Require(database->GetWithSeq({}, "anchor", &value, &sequence).IsCorruption() &&
                value.empty() && sequence == UINT64_MAX,
            "GetWithSeq returned malformed value/sequence");
    {
        ReadOptions read;
        read.snapshot = database->GetSnapshot();
        value = {99};
        Require(database->Get(read, "anchor", &value).IsCorruption() && value.empty(),
                "snapshot Get bypassed malformed record");
    }
    // More than one existing io_uring window exercises cleanup of both the
    // current disk wave and CPU-prepared lookahead candidates after errors.
    std::array<Slice, 67> keys;
    keys.fill("anchor");
    std::array<std::vector<uint8_t>, 67> values;
    std::array<Status, 67> statuses;
    for (auto& bytes : values) bytes = {99};
    Ok(database->MultiGet({}, keys.data(), keys.size(), values.data(), statuses.data()));
    for (size_t i = 0; i < keys.size(); ++i)
        Require(statuses[i].IsCorruption() && values[i].empty(), "MultiGet hid malformed record");
    for (bool reverse : {false, true}) {
        auto iterator = database->NewIterator();
        if (reverse) iterator->SeekToLast(); else iterator->SeekToFirst();
        Require(!iterator->Valid() && iterator->status().IsCorruption(),
                "iterator accepted malformed record");
    }
    NoSnapshots(*database);
}
void PublicReads(const Options& options, const std::string& directory, unsigned mode) {
    std::unique_ptr<DB> database;
    Ok(DB::Open(options, directory, &database));
    DatabaseSnapshotTestPeer::Pause pause(ShutdownTestPeer::Native(*database));
    SstDamage file(directory);
    const auto damaged = DamageRecord(file.original, mode);
    file.changed = true;
    Write(file.path, damaged);
    CorruptReads(database.get());
    Require(Read(file.path) == damaged, "failed reads modified corrupt SST");
    file.Restore();
    Ok(database->Close());
}
void NativeOwners(const Options& options, const std::string& directory, unsigned mode) {
    DatabaseConfig config;
    Ok(BuildPublicDatabaseConfig(options, directory, &config));
    Database database(config);
    DatabaseSnapshotTestPeer::Pause pause(database);
    SstDamage file(directory);
    const auto damaged = DamageRecord(file.original, mode);
    file.changed = true;
    Write(file.path, damaged);
    const auto before = DatabaseSnapshotTestPeer::Capture(database);
    const std::string key = ColumnFamilyRegistry::Prefix(0) + "anchor";
    const auto clean = [&] {
        Require(DatabaseSnapshotTestPeer::Released(database, before),
                "malformed read retained bucket, metadata or FD owners");
    };
    std::vector<uint8_t> value{99};
    uint64_t sequence = 42;
    std::error_code error;
    Require(!database.GetWithSeq(reinterpret_cast<const uint8_t*>(key.data()), key.size(),
                value, sequence, error) && error == std::errc::illegal_byte_sequence &&
                value.empty() && sequence == UINT64_MAX,
            "native scalar read did not report corruption");
    clean();
    std::array<Slice, 67> keys;
    keys.fill(key);
    std::array<std::vector<uint8_t>, 67> values;
    std::array<Status, 67> statuses;
    Ok(database.MultiGet({}, keys.data(), keys.size(), values.data(), statuses.data()));
    for (const auto& status : statuses) Require(status.IsCorruption(), "native MultiGet status");
    clean();
    {
        auto iterator = database.NewIterator();
        iterator->SeekToFirst();
        Require(!iterator->Valid() && iterator->status().IsCorruption(), "native iterator status");
    }
    clean();
    Require(Read(file.path) == damaged, "native failed reads modified corrupt SST");
    file.Restore();
    database.Shutdown();
}
void TransportError(const Options& options, const fs::path& directory) {
    std::unique_ptr<DB> database;
    Ok(DB::Open(options, directory.string(), &database));
    DatabaseSnapshotTestPeer::Pause pause(ShutdownTestPeer::Native(*database));
    struct stat info{};
    Require(::stat(OnlySst(directory).c_str(), &info) == 0, "stat transport fixture");
    ReadFailure failure{info.st_dev, info.st_ino};
    {
        ArmFailure armed(failure);
        std::vector<uint8_t> value{99};
        uint64_t sequence = 42;
        Require(database->GetWithSeq({}, "anchor", &value, &sequence).IsIOError() &&
                    value.empty() && sequence == UINT64_MAX,
                "transport refusal became corruption or returned bytes");
        Slice key("anchor");
        Status status;
        Ok(database->MultiGet({}, &key, 1, &value, &status));
        Require(status.IsIOError() && value.empty(), "MultiGet reclassified transport refusal");
        auto iterator = database->NewIterator();
        iterator->SeekToFirst();
        Require(!iterator->Valid() && iterator->status().IsIOError(), "iterator reclassified transport refusal");
    }
    Require(failure.calls.load() >= 3, "transport fixture did not intercept each reader");
    NoSnapshots(*database);
    std::vector<uint8_t> value;
    Ok(database->Get({}, "anchor", &value));
    Require(std::string(value.begin(), value.end()) == "new-value", "cleared read refusal changed data");
    Ok(database->Close());
}
void DamagedExtent(const Options& options, const fs::path& directory,
                   const std::string& expected, bool missing, uint64_t remaining) {
    std::unique_ptr<DB> database;
    Ok(DB::Open(options, directory.string(), &database));
    DatabaseSnapshotTestPeer::Pause pause(ShutdownTestPeer::Native(*database));
    SstDamage file(directory);
    Require(file.original.size() > remaining, "extent fixture did not shorten its SST");
    // The existing manual-compaction claim fence separates foreground parser
    // assertions from the independently tested terminal background failure.
    file.changed = true;
    if (missing) {
        fs::rename(file.path, file.hidden);
        // Publication owns an open descriptor. A pathname rename must not
        // invalidate that existing reader; the same inode remains readable.
        // Missing files at publication are covered by the failed-open fixture.
        std::vector<uint8_t> value;
        uint64_t sequence = UINT64_MAX;
        Ok(database->GetWithSeq({}, "anchor", &value, &sequence));
        Require(std::string(value.begin(), value.end()) == expected && sequence != UINT64_MAX,
                "pathname rename invalidated a published file descriptor");
        std::array<Slice, 2> keys{Slice("anchor"), Slice("anchor")};
        std::array<std::vector<uint8_t>, 2> values;
        std::array<Status, 2> statuses;
        Ok(database->MultiGet({}, keys.data(), keys.size(), values.data(), statuses.data()));
        for (size_t i = 0; i < keys.size(); ++i) {
            Ok(statuses[i]);
            Require(std::string(values[i].begin(), values[i].end()) == expected,
                    "renamed-file MultiGet changed bytes");
        }
        auto iterator = database->NewIterator({});
        iterator->Seek("anchor");
        Require(iterator->Valid() && iterator->key().ToString() == "anchor" &&
                iterator->value().ToString() == expected && iterator->status().ok(),
                "pathname rename invalidated a scan's published descriptor");
    } else {
        fs::resize_file(file.path, remaining);
        CorruptReads(database.get());
    }
    file.Restore();
    std::vector<uint8_t> value;
    Ok(database->Get({}, "anchor", &value));
    Require(std::string(value.begin(), value.end()) == expected,
            "restored extent did not recover the unchanged value");
    NoSnapshots(*database);
    Ok(database->Close());
}
void ExtentErrors(const Options& options, const fs::path& baseline, const fs::path& root) {
    for (unsigned mode = 0; mode < 3; ++mode) {
        const auto directory = root / ("extent-" + std::to_string(mode));
        fs::copy(baseline, directory, fs::copy_options::recursive);
        DamagedExtent(options, directory, "new-value", mode == 0,
                      mode == 2 ? kRecordPageBytes / 2 : 0);
    }
    // A valid first page followed by EOF exercises continuation reads after a
    // whole-page prefix, including clearing partially assembled Get values.
    const auto directory = root / "extent-whole-page";
    const std::string spanning(2 * kRecordPageBytes, 'v');
    {
        std::unique_ptr<DB> database;
        Ok(DB::Open(options, directory.string(), &database));
        Ok(database->Put({}, "anchor", spanning));
        Ok(database->Flush());
        Ok(database->Close());
    }
    DamagedExtent(options, directory, spanning, false, kRecordPageBytes);
}
void Run(const fs::path& root) {
    const auto options = Fixture();
    const auto baseline = root / "baseline";
    {
        std::unique_ptr<DB> database;
        Ok(DB::Open(options, baseline.string(), &database));
        Ok(database->Put({}, "anchor", "old-value"));
        auto snapshot = database->GetSnapshot();
        Ok(database->Put({}, "anchor", "new-value"));
        Ok(database->Flush());
        snapshot = {};
        Ok(database->Close());
    }
    TransportError(options, baseline);
    ExtentErrors(options, baseline, root);
    for (unsigned mode = 0; mode < 6; ++mode) {
        const auto directory = root / ("corrupt-" + std::to_string(mode));
        fs::copy(baseline, directory, fs::copy_options::recursive);
        PublicReads(options, directory.string(), mode);
        NativeOwners(options, directory.string(), mode);
        std::unique_ptr<DB> restored;
        Ok(DB::Open(options, directory.string(), &restored));
        std::vector<uint8_t> value;
        Ok(restored->Get({}, "anchor", &value));
        Require(std::string(value.begin(), value.end()) == "new-value", "restored page lost newest version");
        Ok(restored->Close());
    }
}
} // namespace

extern "C" ssize_t __real_pread(int, void*, size_t, off_t);
extern "C" ssize_t __wrap_pread(int fd, void* buffer, size_t bytes, off_t offset) {
    if (auto* failure = read_failure.load()) {
        struct stat info{};
        if (::fstat(fd, &info) == 0 && info.st_dev == failure->device && info.st_ino == failure->inode) {
            ++failure->calls;
            errno = EIO;
            return -1;
        }
    }
    return __real_pread(fd, buffer, bytes, offset);
}

int main() {
    char pattern[] = "/tmp/axiom-get-corruption-XXXXXX";
    const char* directory = ::mkdtemp(pattern);
    if (!directory) return 1;
    const fs::path root(directory);
    try {
        // These correctness-only transport switches make the pread fault
        // deterministic; they do not alter any database/benchmark geometry.
        Require(::setenv("AXIOM_URING_READ", "0", 1) == 0 &&
                    ::setenv("AXIOM_SCAN_URING", "0", 1) == 0,
                "fixture pread transport setup");
        Run(root);
        fs::remove_all(root);
        std::cout << "PASS checked record corruption and foreground owner cleanup\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        fs::remove_all(root);
        return 1;
    }
}
