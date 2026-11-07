#include "axiom/db.h"
#include "axiom/sst_file_writer.h"
#include "external_run.h"

#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <future>
#include <iostream>
#include <map>
#include <mutex>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>

namespace axiom {
struct IngestTestPeer {
    static void Hook(DB& db, std::function<void(const char*)> hook) {
        db.SetIngestTestHook(std::move(hook));
    }
};
}
namespace {
using namespace std::chrono_literals;
enum class Failure { None, Read, Checksum };
struct CopyGate {
    std::mutex mutex;
    std::condition_variable changed;
    std::atomic<bool> armed{false};
    dev_t device = 0;
    ino_t held_inode = 0, sibling_inode = 0;
    bool held = false, released = false, sibling_completed = false;
    Failure failure = Failure::None;
    void Release() {
        std::lock_guard<std::mutex> lock(mutex);
        released = true;
        changed.notify_all();
    }
} gate;
void Require(bool ok, const std::string& why) {
    if (!ok) throw std::runtime_error(why);
}
void Ok(const axiom::Status& status) { Require(status.ok(), status.ToString()); }
}

extern "C" ssize_t __real_read(int, void*, size_t);
extern "C" ssize_t __wrap_read(int fd, void* data, size_t size) {
    if (!gate.armed.load(std::memory_order_acquire)) return __real_read(fd, data, size);
    struct stat st{};
    if (::fstat(fd, &st) != 0 || st.st_dev != gate.device)
        return __real_read(fd, data, size);
    if (st.st_ino == gate.held_inode) {
        std::unique_lock<std::mutex> lock(gate.mutex);
        gate.held = true;
        gate.changed.notify_all();
        gate.changed.wait(lock, [] { return gate.released; });
    } else if (st.st_ino == gate.sibling_inode) {
        {
            std::unique_lock<std::mutex> lock(gate.mutex);
            gate.changed.wait(lock, [] { return gate.held || gate.released; });
        }
        const auto result = __real_read(fd, data, size);
        {
            std::lock_guard<std::mutex> lock(gate.mutex);
            gate.sibling_completed = true;
            gate.changed.notify_all();
        }
        if (gate.failure == Failure::Read) { errno = EIO; return -1; }
        if (gate.failure == Failure::Checksum && result > 0)
            static_cast<unsigned char*>(data)[0] ^= 1;
        return result;
    }
    return __real_read(fd, data, size);
}

namespace {
axiom::Options Fixture() {
    // Existing bounded ingest correctness profile; never a benchmark profile.
    axiom::Options o;
    o.disable_wal = true;
    o.memory_budget_bytes = 8u << 20;
    o.memtable_shards = 2;
    o.adaptive_memtable_shards = false;
    o.memtable_bytes = 256u << 10;
    o.flush_threads = 2;
    o.compaction_threads = 2;
    o.k_l0 = 2;
    o.k_general = 2;
    o.routing_bits = 12;
    return o;
}
void Check(axiom::DB& db, bool imported) {
    std::map<std::string, std::string> expected{{"seed", "retained"}};
    if (imported) { expected["a"] = "first"; expected["z"] = "second"; }
    auto iterator = db.NewIterator();
    iterator->SeekToFirst();
    for (const auto& [key, value] : expected) {
        std::vector<uint8_t> actual;
        Ok(db.Get({}, key, &actual));
        Require(std::string(actual.begin(), actual.end()) == value, "copy test point mismatch");
        Require(iterator->Valid() && iterator->key().ToString() == key &&
                    iterator->value().ToString() == value, "copy test model mismatch");
        iterator->Next();
    }
    Require(!iterator->Valid(), "copy test extra record");
    Ok(iterator->status());
}
void Exercise(const std::filesystem::path& root, Failure failure) {
    std::filesystem::create_directories(root);
    const std::string source = (root / "source").string();
    const std::array<std::string, 2> keys{"a", "z"}, values{"first", "second"};
    std::array<bool, 2> emitted{};
    std::vector<axiom::SstFileWriter::Source> lanes;
    for (size_t i = 0; i < keys.size(); ++i) lanes.emplace_back([&, i](auto* record, bool* end) {
        if (emitted[i]) { *end = true; return axiom::Status{}; }
        emitted[i] = true;
        record->key = keys[i]; record->value = values[i];
        return axiom::Status{};
    });
    Ok(axiom::SstFileWriter::WriteParallel({}, source, lanes));
    axiom::ExternalRun manifest;
    Ok(axiom::ExternalRun::Load(source, &manifest));
    std::vector<std::string> ssts;
    for (const auto& file : manifest.files)
        if (std::filesystem::path(file.name).extension() == ".sst") ssts.push_back(source + "/" + file.name);
    Require(ssts.size() == 2, "copy concurrency fixture needs two independent SSTs");
    struct stat held{}, sibling{};
    Require(::stat(ssts[0].c_str(), &held) == 0 && ::stat(ssts[1].c_str(), &sibling) == 0 &&
                held.st_dev == sibling.st_dev && held.st_ino != sibling.st_ino, "copy inode identities missing");
    gate.device = held.st_dev; gate.held_inode = held.st_ino; gate.sibling_inode = sibling.st_ino;
    gate.held = gate.released = gate.sibling_completed = false;
    gate.failure = failure;
    const auto options = Fixture();
    const std::string database = (root / "db").string();
    std::unique_ptr<axiom::DB> db;
    Ok(axiom::DB::Open(options, database, &db));
    Ok(db->Put({}, "seed", "retained"));
    std::atomic<bool> validation_started{false};
    axiom::IngestTestPeer::Hook(*db, [&](const char* phase) {
        if (std::string_view(phase) == "before_validation") validation_started.store(true);
    });
    gate.armed.store(true, std::memory_order_release);
    auto ingest = std::async(std::launch::async, [&] { return db->IngestExternalFile(source); });
    // Declared after the future, so assertion unwinding releases the held I/O
    // before the future's destructor joins the import caller.
    struct ReleaseGuard { ~ReleaseGuard() { gate.Release(); gate.armed.store(false); } } release;
    bool held_reached, sibling_completed;
    {
        std::unique_lock<std::mutex> lock(gate.mutex);
        held_reached = gate.changed.wait_for(lock, 5s, [] { return gate.held; });
        sibling_completed = gate.changed.wait_for(lock, 5s, [] { return gate.sibling_completed; });
    }
    const bool joined_before_return = ingest.wait_for(50ms) == std::future_status::timeout;
    const bool validation_waited = !validation_started.load();
    Check(*db, false);
    gate.Release();
    const auto result = ingest.get();
    gate.armed.store(false, std::memory_order_release);
    axiom::IngestTestPeer::Hook(*db, {});
    Require(held_reached && sibling_completed,
            "independent copy did not reach actual I/O while its sibling was held: held=" +
                std::to_string(held_reached) + " sibling=" + std::to_string(sibling_completed) +
                " result=" + result.ToString());
    Require(joined_before_return && validation_waited, "validation or cleanup escaped the complete-copy barrier");
    if (failure == Failure::None) {
        Ok(result);
        Require(validation_started.load(), "semantic validation was skipped");
    } else {
        Require(failure == Failure::Read ? result.IsIOError() : result.IsCorruption(),
                "copy failure was lost or misclassified: " + result.ToString());
        Require(!validation_started.load(), "failed copy reached semantic validation");
    }
    Check(*db, failure == Failure::None);
    for (const auto& entry : std::filesystem::directory_iterator(database))
        Require(entry.path().filename().string().rfind(".ingest-", 0) != 0, "private staging survived joined cleanup");
    for (const auto& file : manifest.files) {
        axiom::ExternalRun::File actual;
        Ok(axiom::ExternalRun::Inspect(source + "/" + file.name, &actual));
        Require(actual.bytes == file.bytes && actual.checksum == file.checksum, "caller-owned source was changed");
    }
    Ok(db->Close()); db.reset();
    Ok(axiom::DB::Open(options, database, &db));
    Check(*db, failure == Failure::None);
    Ok(db->Close());
}
}

int main() {
    if (std::thread::hardware_concurrency() < 2) {
        std::cout << "SKIP copy overlap requires the existing worker limit to permit two workers\n";
        return 77;
    }
    const auto root = std::filesystem::temp_directory_path() / ("axiom-ingest-copy-" + std::to_string(getpid()));
    try {
        Exercise(root / "success", Failure::None);
        Exercise(root / "read_error", Failure::Read);
        Exercise(root / "checksum_error", Failure::Checksum);
        std::filesystem::remove_all(root);
        std::cout << "PASS independent copy I/O, complete-copy validation barrier, joined failure cleanup, checksums and reopen\n";
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << " evidence=" << root << '\n';
        return 1;
    }
}
