#include "axiom/db.h"
#include "column_family_registry.h"
#include "storage_io.h"
#include "wal_flush_coverage.h"
#include "wal_frame.h"

#include <algorithm>
#include <filesystem>
#include <fcntl.h>
#include <iostream>
#include <map>
#include <unistd.h>

namespace { thread_local bool fail_repair_sync = false; }
extern "C" int __real_fsync(int);
extern "C" int __real_fdatasync(int);
extern "C" int __wrap_fsync(int fd) {
    if (fail_repair_sync) { errno = EIO; return -1; }
    return __real_fsync(fd);
}
extern "C" int __wrap_fdatasync(int fd) {
    if (fail_repair_sync) { errno = EIO; return -1; }
    return __real_fdatasync(fd);
}

namespace {
namespace fs = std::filesystem;
namespace frame = axiom::wal_frame;
namespace storage = axiom::storage;
using Bytes = std::vector<uint8_t>;
void Require(bool ok, const std::string& why) {
    if (!ok) throw std::runtime_error(why);
}
void Ok(const axiom::Status& status) { Require(status.ok(), status.ToString()); }
std::string Key(const char* key) { return axiom::ColumnFamilyRegistry::Prefix(0) + key; }
Bytes Header() {
    Bytes bytes(frame::kPage, 0);
    const auto header = frame::Header(frame::kFileMagic, frame::kPage, 0);
    std::copy(header.begin(), header.end(), bytes.begin());
    return bytes;
}
void Append(Bytes& bytes, const axiom::WriteBatch& batch, uint64_t first) {
    const auto header = frame::Header(frame::kBatchMagic, batch.ByteSize(), first);
    bytes.insert(bytes.end(), header.begin(), header.end());
    const auto data = batch.Data();
    bytes.insert(bytes.end(), data.data(), data.data() + data.size());
    std::array<uint8_t, frame::kTrailer> trailer{};
    frame::Store64(trailer.data(), frame::Checksum(data.data(), data.size()));
    bytes.insert(bytes.end(), trailer.begin(), trailer.end());
}
void Pad(Bytes& bytes) {
    bytes.resize((bytes.size() + frame::kPage - 1) / frame::kPage * frame::kPage, 0);
}
void Store(const std::string& path, const Bytes& bytes) {
    const int fd = storage::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    Require(fd >= 0, "open fixture WAL");
    size_t at = 0;
    while (at < bytes.size()) {
        const auto n = storage::write(fd, bytes.data() + at, bytes.size() - at);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { storage::close(fd); throw std::runtime_error("write fixture WAL"); }
        at += n;
    }
    const int synced = storage::fsync(fd), closed = storage::close(fd);
    Require(synced == 0 && closed == 0, "persist fixture WAL");
}
std::map<std::string, Bytes> Logs(const std::string& directory) {
    std::map<std::string, Bytes> logs;
    for (const auto& entry : storage::fs::directory_iterator(directory)) {
        if (entry.path().extension() != ".wal") continue;
        const auto name = entry.path().string();
        const int fd = storage::open(name.c_str(), O_RDONLY);
        Require(fd >= 0, "open saved WAL");
        struct stat info{};
        Require(storage::fstat(fd, &info) == 0, "stat saved WAL");
        Bytes bytes(info.st_size);
        size_t at = 0;
        while (at < bytes.size()) {
            const auto n = storage::pread(fd, bytes.data() + at, bytes.size() - at, at);
            if (n < 0 && errno == EINTR) continue;
            Require(n > 0, "read saved WAL"); at += n;
        }
        Require(storage::close(fd) == 0, "close saved WAL");
        logs.emplace(name, std::move(bytes));
    }
    return logs;
}
axiom::Options Options() {
    axiom::Options options;
    // Bounded correctness settings, independent of benchmark profiles.
    options.memory_budget_bytes = 8u << 20; options.memtable_bytes = 256u << 10;
    options.memtable_shards = 2; options.adaptive_memtable_shards = false;
    options.flush_threads = options.compaction_threads = 2;
    options.k_l0 = options.k_general = 2; options.routing_bits = 12;
    return options;
}
void Value(axiom::DB& db, const char* key, const char* expected) {
    std::vector<uint8_t> got;
    const auto status = db.Get({}, key, &got);
    if (!expected) Require(status.IsNotFound(), std::string("unexpected key: ") + key);
    else { Ok(status); Require(std::string(got.begin(), got.end()) == expected, key); }
}
enum class Damage {
    Payload, HeaderChecksum, Magic, ShortFrame, LargePayload, Padding,
    InteriorPayload, InteriorHeader, OlderPayload, OlderShort,
    FileHeader, Semantic, NewerEmpty, OlderAndTail
};
struct Case { const char* name; Damage damage; bool recover; };
const Case cases[] = {
    {"tail-payload", Damage::Payload, true},
    {"tail-header-checksum", Damage::HeaderChecksum, true},
    {"tail-magic", Damage::Magic, true},
    {"tail-short", Damage::ShortFrame, true},
    {"tail-large", Damage::LargePayload, true},
    {"tail-padding", Damage::Padding, true},
    {"interior-payload", Damage::InteriorPayload, false},
    {"interior-header", Damage::InteriorHeader, false},
    {"older-payload", Damage::OlderPayload, false},
    {"older-short", Damage::OlderShort, false},
    {"file-header", Damage::FileHeader, false},
    {"valid-checksum-invalid-batch", Damage::Semantic, false},
    {"newer-empty-segment", Damage::NewerEmpty, false},
    {"older-corruption-and-repairable-tail", Damage::OlderAndTail, false},
};
void Run(const fs::path& root, bool pool, const Case& test) {
    fs::create_directories(root);
    auto options = Options();
    storage::Options storage_options;
    const auto directory = (root / "db").string();
    if (pool) {
        const auto backing = (root / "pool").string();
        storage::CreatePrewrittenFile(backing, 128ull << 20);
        storage_options = {storage::Backend::PrewrittenFile, backing};
    }
    storage::Mount mount(directory, storage_options);
    std::unique_ptr<axiom::DB> db;
    Ok(axiom::DB::Open(options, directory, &db));
    axiom::WriteOptions sync; sync.sync = true;
    Ok(db->Put(sync, "seed", "durable")); Ok(db->Close()); db.reset();
    const auto first = axiom::WalFlushCoverage(directory).recovered_before();
    axiom::WriteBatch old, good, bad, later;
    Ok(old.Put(Key("old"), "old"));
    Ok(good.Put(Key("good"), "good")); Ok(good.Delete(Key("seed")));
    Ok(bad.Put(Key("half-a"), test.damage == Damage::LargePayload ? std::string(3 * frame::kPage, 'v') : "a"));
    Ok(bad.Put(Key("half-b"), "b")); Ok(later.Put(Key("later"), "later"));
    auto older = Header(), newest = Header();
    Append(older, old, first); Pad(older);
    Append(newest, good, first + old.Count());
    const size_t good_end = newest.size();
    Pad(newest);
    const size_t tail = newest.size();
    Append(newest, bad, first + old.Count() + good.Count());
    switch (test.damage) {
    case Damage::HeaderChecksum: case Damage::InteriorHeader:
        newest[tail + 24] ^= 1; break;
    case Damage::Magic: newest[tail + 1] ^= 1; break;
    case Damage::ShortFrame: newest.resize(tail + frame::kHeader + 5); break;
    case Damage::Padding:
        newest.resize(tail); newest[good_end + 3] = 1; break;
    case Damage::OlderAndTail:
        newest[tail + frame::kHeader + 1] ^= 1;
        [[fallthrough]];
    case Damage::OlderPayload:
        older[frame::kPage + frame::kHeader + 1] ^= 1; break;
    case Damage::OlderShort:
        older.resize(frame::kPage + frame::kHeader + 5); break;
    case Damage::FileHeader: newest[24] ^= 1; break;
    case Damage::Semantic:
        newest[tail + frame::kHeader] ^= 1;
        frame::Store64(newest.data() + newest.size() - frame::kTrailer,
                       frame::Checksum(newest.data() + tail + frame::kHeader, bad.ByteSize()));
        break;
    default: newest[tail + frame::kHeader + 1] ^= 1; break;
    }
    if (test.damage == Damage::InteriorPayload || test.damage == Damage::InteriorHeader) {
        // The following valid header crosses the scanner's page-sized buffer.
        newest.resize(tail + frame::kPage - 7, 0);
        Append(newest, later, first + old.Count() + good.Count() + bad.Count());
    }
    Store(directory + "/wal-9.wal", older);
    Store(directory + "/wal-10.wal", newest);
    if (test.damage == Damage::NewerEmpty) Store(directory + "/wal-11.wal", {});
    const auto before = Logs(directory);
    const auto opened = axiom::DB::Open(options, directory, &db);
    if (!test.recover) {
        Require(opened.IsCorruption() && !db, "corruption was not refused: " + opened.ToString());
        Require(Logs(directory) == before, "refused recovery modified a WAL");
        return;
    }
    Ok(opened);
    Value(*db, "old", "old"); Value(*db, "good", "good"); Value(*db, "seed", nullptr);
    Value(*db, "half-a", nullptr); Value(*db, "half-b", nullptr);
    Ok(db->Put(sync, "after", "after")); Ok(db->Close()); db.reset();
    Ok(axiom::DB::Open(options, directory, &db));
    Value(*db, "old", "old"); Value(*db, "good", "good"); Value(*db, "after", "after");
    Value(*db, "seed", nullptr); Value(*db, "half-a", nullptr); Value(*db, "half-b", nullptr);
    Ok(db->Close());
}
void RepairFailure(const fs::path& root, bool pool) {
    fs::create_directories(root);
    const auto directory = (root / "db").string();
    storage::Options storage_options;
    if (pool) {
        storage_options = {storage::Backend::PrewrittenFile, (root / "pool").string()};
        storage::CreatePrewrittenFile(storage_options.path, 128ull << 20);
    }
    storage::Mount mount(directory, storage_options);
    storage::fs::create_directories(directory);
    axiom::WriteBatch good, bad;
    Ok(good.Put(Key("good"), "good")); Ok(bad.Put(Key("bad"), "bad"));
    auto bytes = Header(); Append(bytes, good, 0);
    const size_t end = bytes.size(); Append(bytes, bad, 1);
    bytes[end + frame::kHeader + 1] ^= 1;
    const auto path = directory + "/wal-10.wal";
    Store(path, bytes);
    axiom::WalFlushCoverage coverage(directory);
    axiom::WalFlushCoverage::TailRepair repair;
    std::vector<std::string> replay;
    const auto covered = coverage.ValidateRetainedLogs(1u << 20, &replay, 1u << 20, &repair);
    Require(covered.empty() && replay == std::vector<std::string>{path} &&
            repair.original_bytes == bytes.size() && repair.valid_bytes == end,
            "wrong tail repair plan");
    Require(Logs(directory).at(path) == bytes, "validation modified a log");
    auto invalid = repair; invalid.valid_bytes = bytes.size() + 1;
    bool refused = false;
    try { coverage.RepairTail(invalid); } catch (const std::system_error&) { refused = true; }
    Require(refused && Logs(directory).at(path) == bytes, "invalid repair modified a log");
    fail_repair_sync = true;
    bool failed = false;
    try { coverage.RepairTail(repair); }
    catch (const std::system_error& error) { failed = error.code().value() == EIO; }
    catch (...) { fail_repair_sync = false; throw; }
    fail_repair_sync = false;
    Require(failed, "repair hid a failed durability barrier");
    Require(Logs(directory).at(path) == Bytes(bytes.begin(), bytes.begin() + end),
            "failed repair damaged a valid frame");
    // Retrying validation after a failed sync must still see the valid prefix;
    // recovery cannot advance its coverage or retire this unflushed record.
    replay.clear();
    Require(coverage.ValidateRetainedLogs(1u << 20, &replay, 1u << 20, &repair).empty() &&
            replay == std::vector<std::string>{path} && repair.path.empty(),
            "retry lost the retained replay prefix");
    Require(frame::Read(path, 1u << 20).frames == 1, "retry lost a good frame");
}
} // namespace
int main() {
    const auto root = fs::temp_directory_path() / ("axiom-wal-tail-" + std::to_string(getpid()));
    unsigned failed = 0, passed = 0;
    for (bool pool : {false, true}) for (const auto& test : cases) {
        const auto path = root / (std::string(pool ? "pool-" : "directory-") + test.name);
        try {
            Run(path, pool, test); ++passed;
            fs::remove_all(path); std::cout << "PASS " << path.filename() << std::endl;
        } catch (const std::exception& error) {
            ++failed; std::cerr << "FAIL " << path.filename() << ": " << error.what() << std::endl;
        }
    }
    for (bool pool : {false, true}) {
        const auto path = root / (pool ? "pool-repair-failure" : "directory-repair-failure");
        try { RepairFailure(path, pool); ++passed; fs::remove_all(path); }
        catch (const std::exception& error) {
            ++failed; std::cerr << "FAIL " << path.filename() << ": " << error.what() << std::endl;
        }
    }
    std::cout << "WAL tail cases passed=" << passed << " failed=" << failed << " evidence=" << root << std::endl;
    if (!failed) fs::remove_all(root);
    return failed ? 1 : 0;
}
