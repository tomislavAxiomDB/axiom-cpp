#include "axiom/db.h"
#include "db_options.h"
#include "external_run.h"
#include <atomic>
#include <filesystem>
#include <fcntl.h>
#include <iostream>
#include <unistd.h>

#ifdef AXIOM_CHECKSUM_TEST_WRAP
static std::atomic<uint64_t> verifications{0};
extern "C" bool __real__ZN5axiom16VerifyRecordPageEPKvj(const void*, uint32_t);
extern "C" bool __wrap__ZN5axiom16VerifyRecordPageEPKvj(const void* page, uint32_t format) {
    verifications.fetch_add(1, std::memory_order_relaxed);
    return __real__ZN5axiom16VerifyRecordPageEPKvj(page, format);
}
#endif
namespace {
namespace io = axiom::storage;
void Require(bool ok, const std::string& why) { if (!ok) throw std::runtime_error(why); }
void Ok(const axiom::Status& status) { Require(status.ok(), status.ToString()); }
axiom::Options Fixture() {
    // Small correctness fixture, separate from every benchmark profile.
    axiom::Options o; o.disable_wal = true; o.memory_budget_bytes = 8u << 20;
    o.memtable_shards = 2; o.adaptive_memtable_shards = false; o.memtable_bytes = 256u << 10;
    o.flush_threads = 2; o.compaction_threads = 2; o.k_l0 = 2; o.k_general = 2; o.routing_bits = 12;
    return o;
}
axiom::DatabaseConfig Config(const std::string& path) {
    axiom::DatabaseConfig c; Ok(axiom::BuildPublicDatabaseConfig(Fixture(), path, &c));
    c.column_family_key_space = false;
    // Isolate reader corruption from background compaction stopping this DB.
    // PublicFailures separately exercises the normal graded compaction path.
    c.size_tiered = false; c.rolling_bottom = false; return c;
}
std::string Sst(const std::string& path) {
    std::string result;
    for (const auto& file : io::fs::directory_iterator(path)) if (file.path().extension() == ".sst") {
        Require(result.empty(), "fixture needs one SST"); result = file.path().string();
    }
    Require(!result.empty(), "missing fixture SST"); return result;
}
void Flip(const std::string& path, off_t offset) {
    const int fd = io::open(path.c_str(), O_RDWR); Require(fd >= 0, "open mutation");
    uint8_t byte; Require(io::pread(fd, &byte, 1, offset) == 1, "read mutation"); byte ^= 1;
    Require(io::pwrite(fd, &byte, 1, offset) == 1 && io::fsync(fd) == 0, "persist mutation");
    Require(io::close(fd) == 0, "close mutation");
}
void ReadCase(const std::string& path, size_t offset, size_t bytes) {
    const auto c = Config(path); const std::string expected(bytes, 'v');
    { axiom::Database db(c); Ok(db.Put({}, "key", expected)); db.ForceFlush(); db.Shutdown(); }
    const auto file = Sst(path);
    axiom::Database db(c); Flip(file, offset);
    std::vector<uint8_t> value{1};
    Require(db.Get({}, "key", &value).IsCorruption() && value.empty(), "Get did not reject damage");
    axiom::Slice key("key"); axiom::Status status;
    Ok(db.MultiGet({}, &key, 1, &value, &status));
    Require(status.IsCorruption() && value.empty(), "MultiGet did not reject damage");
    axiom::Database::ScanBuffer rows;
    Require(db.Scan({}, {}, 10, &rows).IsCorruption() && rows.entries.empty(), "Scan did not reject damage");
    for (bool reverse : {false, true}) {
        auto it = db.NewIterator(); if (reverse) it->SeekToLast(); else it->SeekToFirst();
        Require(!it->Valid() && it->status().IsCorruption(), "iterator did not reject damage");
    }
    // Rejected bytes may never enter the cache. Restoring the same immutable
    // test file must make a subsequent cache miss succeed without reopening.
    Flip(file, offset); Ok(db.Get({}, "key", &value));
    Require(std::string(value.begin(), value.end()) == expected, "restored value differs");
#ifdef AXIOM_CHECKSUM_TEST_WRAP
    const auto before = verifications.load();
#endif
    Ok(db.Get({}, "key", &value)); Ok(db.Scan({}, {}, 10, &rows));
#ifdef AXIOM_CHECKSUM_TEST_WRAP
    Require(verifications.load() == before, "verified cache hits repeated checksum work");
#endif
    db.Shutdown();
}
void PublicFailures(const std::string& root) {
    const auto path = root + "/public-failures";
    std::unique_ptr<axiom::DB> db;
    Ok(axiom::DB::Open(Fixture(), path, &db)); Ok(db->Put({}, "key", "retained")); Ok(db->Close()); db.reset();
    const auto file = Sst(path); Flip(file, 2000);
    Ok(axiom::DB::Open(Fixture(), path, &db));
    Require(db->CompactRange().IsCorruption(), "manual compaction did not report corruption");
    const auto closed = db->Close(); Require(closed.ok() || closed.IsCorruption(), "unexpected close failure"); db.reset();
    Require(io::fs::exists(file), "failed manual compaction retired its source");
    Flip(file, 2000); Ok(axiom::DB::Open(Fixture(), path, &db));
    std::vector<uint8_t> value; Ok(db->Get({}, "key", &value));
    Require(std::string(value.begin(), value.end()) == "retained", "failed compaction lost source data");
    Ok(db->Close()); db.reset();
    std::string meta;
    for (const auto& entry : io::fs::directory_iterator(path)) if (entry.path().extension() == ".rmeta") {
        Require(meta.empty(), "unknown-format fixture needs one run"); meta = entry.path().string();
    }
    Require(!meta.empty(), "missing metadata fixture");
    // The reopen above may legitimately compact the restored run into a new
    // run before Close, or leave the empty output of a compaction that Close
    // interrupted. Refusal must keep the remaining run's own data file.
    const auto stem = io::fs::path(meta).stem().string() + "-";
    std::string current;
    for (const auto& entry : io::fs::directory_iterator(path)) {
        const auto name = entry.path().filename().string();
        if (entry.path().extension() == ".sst" && name.compare(0, stem.size(), stem) == 0) {
            Require(current.empty(), "remaining run needs one SST"); current = entry.path().string();
        }
    }
    Require(!current.empty(), "missing remaining run SST");
    const int fd = io::open(meta.c_str(), O_RDWR); Require(fd >= 0, "open metadata mutation");
    struct stat st{}; Require(io::fstat(fd, &st) == 0 && st.st_size > 32, "stat metadata");
    std::vector<uint8_t> original(st.st_size); Require(io::pread(fd, original.data(), original.size(), 0) == st.st_size, "read metadata");
    for (size_t field : {original.size() - 16, original.size() - 12}) {
        auto changed = original; const uint32_t unknown = 99; std::memcpy(changed.data() + field, &unknown, 4);
        uint64_t hash = 1469598103934665603ull;
        for (size_t i = 0; i < changed.size() - 8; ++i) { hash ^= changed[i]; hash *= 1099511628211ull; }
        std::memcpy(changed.data() + changed.size() - 8, &hash, 8);
        Require(io::pwrite(fd, changed.data(), changed.size(), 0) == st.st_size && io::fsync(fd) == 0, "write unknown format");
        Require(axiom::DB::Open(Fixture(), path, &db).IsCorruption() && !db, "Open accepted unknown page codec");
        Require(io::fs::exists(current), "unknown-format refusal deleted data");
    }
    Require(io::pwrite(fd, original.data(), original.size(), 0) == st.st_size && io::fsync(fd) == 0, "restore metadata"); io::close(fd);
    Ok(axiom::DB::Open(Fixture(), path, &db)); Ok(db->Get({}, "key", &value)); Ok(db->Close());
}
void IngestCase(const std::string& root) {
    const auto source = root + "/external"; bool emitted = false;
    Ok(axiom::SstFileWriter::Write({}, source, [&](auto* record, bool* end) {
        if (emitted) { *end = true; return axiom::Status{}; }
        emitted = true; record->key = "key"; record->value = "original"; return axiom::Status{};
    }));
    const auto file = Sst(source); Flip(file, 2000);
    // Re-sign the bundle checksum so the independent page check must catch it.
    axiom::ExternalRun manifest; Ok(axiom::ExternalRun::Load(source, &manifest));
    for (auto& item : manifest.files) if (item.name == std::filesystem::path(file).filename())
        Ok(axiom::ExternalRun::Inspect(file, &item));
    Ok(manifest.Save(source));
    std::unique_ptr<axiom::DB> db; Ok(axiom::DB::Open(Fixture(), root + "/ingest", &db));
    Require(db->IngestExternalFile(source).IsCorruption(), "ingest trusted a damaged page with a valid bundle checksum");
    std::vector<uint8_t> value; Require(db->Get({}, "key", &value).IsNotFound(), "failed ingest published data"); Ok(db->Close());
}
}
int main() {
    const auto root = (std::filesystem::temp_directory_path() / ("axiom-page-corruption-" + std::to_string(getpid()))).string();
    try {
        std::filesystem::create_directories(root);
        for (bool pool : {false, true}) {
            const auto logical = root + (pool ? "/pool-db" : "/directory");
            std::unique_ptr<io::Mount> mount;
            if (pool) { const auto backing = root + "/pool"; io::CreatePrewrittenFile(backing, 256ull << 20);
                mount = std::make_unique<io::Mount>(logical, io::Options{io::Backend::PrewrittenFile, backing}); }
            for (size_t offset : {size_t{2000}, size_t{0}, size_t{1}, size_t{12}, size_t{4092}, size_t{4095}, size_t{4136}})
                ReadCase(logical + "/case-" + std::to_string(offset), offset, offset > 4095 ? 12000 : 64);
        }
        PublicFailures(root); IngestCase(root);
        std::cout << "PASS directory/pool Get, MultiGet, scan, forward/reverse iterator, rejected-page cache admission, cache reuse and ingest\n";
    } catch (const std::exception& e) { std::cerr << "FAIL " << e.what() << " evidence=" << root << '\n'; return 1; }
}
