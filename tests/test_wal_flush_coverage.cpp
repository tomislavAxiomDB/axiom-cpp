#include "database.h"
#include "record_format.h"
#include "storage_io.h"
#include "varint.h"
#include "wal_flush_coverage.h"

#include <array>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <sys/stat.h>
#include <unistd.h>

namespace {
bool fail_file_sync = false;
}
extern "C" int __real_fsync(int fd);
extern "C" int __wrap_fsync(int fd) {
    struct stat info{};
    if (::fstat(fd, &info) == 0 && S_ISREG(info.st_mode) && fail_file_sync) {
        errno = EIO;
        return -1;
    }
    return __real_fsync(fd);
}

namespace axiom {
struct ShutdownTestPeer {
    static WriteSequenceDomain::Reservation Reserve(Database& db, WriteSequenceDomain::Lease& lease) {
        return db.write_sequences_.Reserve(db.next_sequence_number_, lease);
    }
};
}
namespace {
using Path = std::filesystem::path;
using Bytes = std::vector<uint8_t>;
void Require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
void Put64(Bytes& bytes, uint64_t value) {
    for (size_t i = 0; i < sizeof(value); ++i) bytes.push_back(static_cast<uint8_t>(value >> (8 * i)));
}
void Field(Bytes& bytes, const std::string& value) {
    std::array<uint8_t, axiom::VARINT_MAX_BYTES> length{};
    const auto count = axiom::EncodeVarint(length.data(), length.size(), value.size());
    bytes.insert(bytes.end(), length.begin(), length.begin() + count);
    bytes.insert(bytes.end(), value.begin(), value.end());
}
void Record(Bytes& bytes, uint64_t sequence, axiom::RecordType kind, const std::string& key, const std::string& value) {
    Put64(bytes, axiom::PackRecordSequence(sequence, kind));
    Field(bytes, key);
    Field(bytes, value);
}
void Store(const Path& path, const Bytes& bytes) {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output.write(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    Require(output.good(), "cannot write fixture");
}
Bytes Read(const Path& path) {
    std::ifstream input(path, std::ios::binary);
    Require(input.good(), "cannot read fixture");
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}
bool Refuses(const Path& directory) {
    try {
        axiom::WalFlushCoverage coverage(directory.string());
        (void)coverage.ValidateRetainedLogs(axiom::WALConfig{}.max_bytes_threshold);
        return false;
    } catch (const std::system_error&) { return true; }
}
void CheckLogs(const Path& directory) {
    std::filesystem::create_directory(directory);
    axiom::WalFlushCoverage coverage(directory.string());
    const auto log = directory / "wal-0.wal";
    Bytes bytes;
    Put64(bytes, 0);
    Record(bytes, 0, axiom::RecordType::kPut, "zero", "");
    Record(bytes, 5, axiom::RecordType::kDelete, "deleted", "");
    Record(bytes, 2, axiom::RecordType::kPut, "out-of-order", "value");
    Put64(bytes, 0); Put64(bytes, 5);
    Store(log, bytes);
    Require(Refuses(directory) && Read(log) == bytes, "missing coverage dropped a sequence-zero WAL");
    coverage.Publish(5);
    Require(Refuses(directory) && Read(log) == bytes, "exclusive bound included an uncovered record");
    coverage.Publish(6);
    coverage.Publish(3);
    axiom::WalFlushCoverage reopened(directory.string());
    Require(reopened.recovered_before() == 6, "coverage regressed");
    const auto logs = reopened.ValidateRetainedLogs(axiom::WALConfig{}.max_bytes_threshold);
    Require(logs.size() == 1 && Read(log) == bytes, "validation changed a covered WAL");

    Bytes unclosed = bytes;
    unclosed.resize(unclosed.size() - 2 * sizeof(uint64_t));
    Store(log, unclosed);
    Require(!Refuses(directory), "covered unclosed log needs a footer");
    for (size_t trim = 1; trim <= sizeof(uint64_t); ++trim) {
        Bytes partial = unclosed;
        partial.resize(partial.size() - trim);
        Store(log, partial);
        Require(Refuses(directory) && Read(log) == partial, "truncated log was changed or accepted");
    }
    Store(log, bytes);
    Bytes uncovered;
    Put64(uncovered, 6);
    Record(uncovered, 6, axiom::RecordType::kPut, "newer", "pending");
    const auto second = directory / "wal-1.wal";
    Store(second, uncovered);
    Require(Refuses(directory) && Read(log) == bytes && Read(second) == uncovered,
            "validation retired a covered log before discovering an uncovered log");
    std::filesystem::remove(second);

    const auto marker = directory / axiom::WalFlushCoverage::kStateFile;
    const auto original = Read(marker);
    fail_file_sync = true;
    bool refused = false;
    try { coverage.Publish(7); } catch (const std::system_error&) { refused = true; }
    fail_file_sync = false;
    Require(refused && Read(marker) == original, "failed marker sync advanced durable coverage");
    Bytes corrupt = original;
    corrupt[8] ^= 1;
    Store(marker, corrupt);
    Require(Refuses(directory) && Read(log) == bytes, "corrupt coverage changed a WAL");
    Store(marker, original);
    reopened.RetireCoveredLogs(logs);
    Require(!std::filesystem::exists(log), "proven log was not retired");
}

void CheckIncompleteWriter(const Path& directory) {
    axiom::DatabaseConfig config;
    config.data_directory = directory.string();
    config.record_format_version = axiom::kTypedRecordFormat;
    config.num_memtables = 2;
    config.adaptive_memtable_shards = false;
    config.max_memtable_size = config.max_adaptive_memtable_size = 256u << 10;
    config.memtable_pipeline_budget_bytes = 8u << 20;
    config.num_flush_threads = config.num_flush_sort_threads = config.num_compaction_threads = 2;
    config.merge_partitions = 2;
    config.k_l0 = config.k_general = 2;
    config.trlmap_bit_space_power = 12;
    config.malloc_trim_interval_ms = 0;
    {
    axiom::Database db(config);
    axiom::WriteSequenceDomain::Lease lease;
    {
        auto pending = axiom::ShutdownTestPeer::Reserve(db, lease);
        Require(pending.first() == 0, "fixture did not hold sequence zero");
        const std::string key = "later", value = "durable";
        Require(!db.Put(reinterpret_cast<const uint8_t*>(key.data()), key.size(),
                        reinterpret_cast<const uint8_t*>(value.data()), value.size()), "fixture Put failed");
        db.ForceFlush();
        axiom::WalFlushCoverage coverage(directory.string());
        Require(coverage.recovered_before() == 0, "forced flush covered an unfinished earlier writer");
    }
    db.ForceFlush();
    axiom::WalFlushCoverage coverage(directory.string());
    Require(coverage.recovered_before() == 2, "completed coverage did not advance");
    db.Shutdown();
    }
    // A valid covered stream may end without a footer. Payload bytes at EOF
    // must never become a recovered sequence number via footer guessing.
    Bytes retained;
    Put64(retained, 1);
    Record(retained, 1, axiom::RecordType::kPut, "later", std::string(32, '\xff'));
    const auto log = directory / "wal-999.wal";
    Store(log, retained);
    {
        axiom::Database db(config);
        Require(!std::filesystem::exists(log), "covered unclosed WAL was not retired");
        const std::string key = "later", value = "after-reopen";
        Require(!db.Put(reinterpret_cast<const uint8_t*>(key.data()), key.size(),
                        reinterpret_cast<const uint8_t*>(value.data()), value.size()),
                "unclosed WAL payload poisoned the recovered sequence clock");
        std::vector<uint8_t> got;
        uint64_t sequence = 0;
        std::error_code error;
        Require(db.GetWithSeq(reinterpret_cast<const uint8_t*>(key.data()), key.size(), got, sequence, error) &&
                    !error && sequence >= 2 && std::string(got.begin(), got.end()) == value,
                "reopen reused a covered sequence or ignored the new value");
        db.Shutdown();
    }
}
} // namespace

int main() {
    try {
        std::string pattern = (std::filesystem::temp_directory_path() / "axiom-wal-coverage.XXXXXX").string();
        const char* made = ::mkdtemp(pattern.data());
        Require(made != nullptr, "cannot make fixture directory");
        const Path root(made);
        CheckLogs(root / "logs");
        CheckIncompleteWriter(root / "database");
        std::filesystem::remove_all(root);
        std::cout << "PASS durable flush coverage, read-only refusal and unfinished-writer boundary\n";
    } catch (const std::exception& error) {
        fail_file_sync = false;
        std::cerr << error.what() << '\n';
        return 1;
    }
}
