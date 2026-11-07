#include "database.h"
#include "axiom/iterator.h"
#include "axiom/write_batch.h"
#include "wal.h"
#include "wal_frame.h"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <map>
#include <set>
#include <stdexcept>
#include <sys/resource.h>
#include <unistd.h>

namespace axiom {
struct WalDurabilityTestPeer {
    struct State {
        std::string current, open;
        uint64_t enqueued, durable, rotations;
    };
    static constexpr size_t Payload() { return Database::kWalCellPayload; }
    static IoRetryContext& Owner(Database& db) { return db.shutdown_io_; }
    static int Error(Database& db) { return db.wal_error_.load(std::memory_order_acquire); }
    static State Snapshot(Database& db) {
        std::lock_guard<std::mutex> lock(db.wal_mutex_);
        return {db.current_wal_file_path_, db.wal_ ? db.wal_->GetConfig().wal_file_path : "",
                db.wal_ring_enq_.position.load(std::memory_order_acquire),
                db.wal_durable_before_.load(std::memory_order_acquire),
                db.wal_rotations_.load(std::memory_order_acquire)};
    }
    static bool Idle(Database& db) {
        std::lock_guard<std::mutex> lock(db.wal_mutex_);
        const auto enqueued = db.wal_ring_enq_.position.load(std::memory_order_acquire);
        return enqueued != 0 && db.wal_drained_before_ == enqueued &&
            db.wal_durable_before_.load(std::memory_order_acquire) >= enqueued &&
            !db.wal_sync_busy_.load(std::memory_order_acquire);
    }
    static void RefuseSuccessor(Database& db) {
        {
            std::lock_guard<std::mutex> lock(db.wal_mutex_);
            // No producers or rotation jobs exist in this fixture. Select
            // only the next identity; the native path and ring remain real.
            db.next_wal_id_.store(10, std::memory_order_relaxed);
        }
        db.RotateWALAsync();
    }
    static bool Joined(Database& db) {
        if (db.wal_drain_thread_.joinable() || db.wal_sync_thread_.joinable() ||
            db.wal_retire_thread_.joinable()) return false;
        for (const auto& thread : db.flush_threads_) if (thread.joinable()) return false;
        for (const auto& thread : db.compaction_threads_) if (thread.joinable()) return false;
        return db.wal_ring_deq_.position == db.wal_ring_enq_.position.load();
    }
};
}

namespace {
namespace fs = std::filesystem;
using namespace axiom;
using Peer = WalDurabilityTestPeer;
using namespace std::chrono_literals;

void Require(bool condition, const std::string& why) {
    if (!condition) throw std::runtime_error(why);
}
void Ok(const Status& status) { Require(status.ok(), status.ToString()); }
void PathError(const Status& status) {
    const auto expected = Status::FromError({ENAMETOOLONG, std::system_category()});
    Require(status.code() == expected.code() && status.message() == expected.message(),
            "expected exact ENAMETOOLONG status, got " + status.ToString());
}
template<class Predicate> void Await(Predicate done, const char* why) {
    const auto end = std::chrono::steady_clock::now() + 5s;
    while (!done() && std::chrono::steady_clock::now() < end) std::this_thread::yield();
    Require(done(), why);
}
std::string Bytes(const fs::path& path) {
    std::ifstream file(path, std::ios::binary);
    Require(bool(file), "cannot read retained file " + path.string());
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}
std::set<std::string> Names(const fs::path& path) {
    std::set<std::string> names;
    for (const auto& file : fs::directory_iterator(path)) names.insert(file.path().filename().string());
    return names;
}
DatabaseConfig NativeConfig(const std::string& path) {
    // Exact existing WAL durability LargeFrame correctness profile from
    // test_wal_failure_drain.cpp. Path length and the next idle identity are
    // the fault; no allocator, worker, memory or storage setting is changed.
    DatabaseConfig config; config.data_directory = path; config.record_format_version = kTypedRecordFormat;
    config.num_memtables = 2; config.adaptive_memtable_shards = false;
    config.max_memtable_size = config.max_adaptive_memtable_size = 16u << 20;
    config.memtable_pipeline_budget_bytes = 128u << 20;
    config.num_flush_threads = config.num_flush_sort_threads = config.num_compaction_threads = 2;
    config.merge_partitions = 2; config.k_l0 = config.k_general = 2;
    config.trlmap_bit_space_power = 12; config.malloc_trim_interval_ms = 0;
    return config;
}
std::error_code Shutdown(Database& db) {
    try { db.Shutdown(); return {}; }
    catch (const std::system_error& error) { return error.code(); }
}
class RetainedWait {
public:
    explicit RetainedWait(IoRetryContext& owner) : owner_(owner), result_(completion_.get_future()),
        worker_([this] {
            try {
                owner_.Wait(EIO, 30s);
                completion_.set_value(0);
            } catch (const IoShutdownError& error) {
                completion_.set_value(error.code().value());
            } catch (...) { completion_.set_exception(std::current_exception()); }
        }) {}
    ~RetainedWait() {
        if (worker_.joinable()) { owner_.BeginClose(); worker_.join(); }
    }
    void JoinedWithPathError() {
        Require(result_.wait_for(5s) == std::future_status::ready,
                "rotation refusal did not wake the retained I/O waiter");
        const int error = result_.get();
        worker_.join();
        Require(error == ENAMETOOLONG, "retained EIO replaced the initiating path refusal");
    }
private:
    IoRetryContext& owner_;
    std::promise<int> completion_;
    std::future<int> result_;
    std::thread worker_;
};

void Run(const fs::path& root, bool abort_policy) {
    const auto base = root / (abort_policy ? "abort-on" : "abort-off");
    constexpr size_t suffix = sizeof("/wal-0.wal") - 1;
    Require(base.string().size() + 1 + suffix < Peer::Payload(), "temporary root is unexpectedly long");
    const auto path = base / std::string(Peer::Payload() - suffix - base.string().size() - 1, 'd');
    fs::create_directories(path);
    Require((path / "wal-0.wal").string().size() == 232 &&
            (path / "wal-10.wal").string().size() == 233 && Peer::Payload() == 232,
            "fixture does not straddle the real WAL marker capacity");
    auto config = NativeConfig(path.string());
    config.abort_on_invariant_violation = abort_policy;
    auto db = std::make_unique<Database>(config);
    const std::map<std::string, std::string> model{
        {"key-0", "durable-zero"}, {"key-1", "durable-one"}, {"key-2", "durable-two"}};
    for (const auto& [key, value] : model)
        Require(!db->Put(reinterpret_cast<const uint8_t*>(key.data()), key.size(),
                         reinterpret_cast<const uint8_t*>(value.data()), value.size()), "native point write failed");
    WriteOptions sync; sync.sync = true;
    WriteBatch empty;
    Ok(db->Write(sync, empty));
    Await([&] { return Peer::Idle(*db); }, "durable native WAL did not become idle");
    const auto before = Peer::Snapshot(*db);
    Require(before.current == before.open && before.current.size() == Peer::Payload() &&
            before.enqueued != 0 && before.durable >= before.enqueued && before.rotations == 0,
            "initial WAL identity is not a durable, one-digit active stream");
    const auto bytes = Bytes(before.current);
    Require(bytes.size() > wal_frame::kPage, "fixture lacks an acknowledged WAL frame");
    const auto names = Names(path);
    {
        RetainedWait retained(Peer::Owner(*db));
        Await([&] { return Peer::Owner(*db).retrying_requests() == 1; },
              "retained I/O waiter was not blocked before rotation");
        Peer::RefuseSuccessor(*db); // Must return, including with abort policy enabled.
        retained.JoinedWithPathError();
    }
    Require(Peer::Error(*db) == ENAMETOOLONG && Peer::Owner(*db).error() == ENAMETOOLONG &&
            Peer::Owner(*db).closing(), "rotation refusal was not published to both WAL and native owner");
    const auto after = Peer::Snapshot(*db);
    Require(after.current == before.current && after.open == before.open &&
            after.enqueued == before.enqueued && after.durable == before.durable &&
            after.rotations == before.rotations, "refused successor changed path, ring or durability publication");
    Require(Names(path) == names && !fs::exists(path / "wal-10.wal") && Bytes(before.current) == bytes,
            "refused successor published a file/marker or changed the old WAL");
    PathError(db->Put({}, "refused", "never"));
    PathError(db->Write(sync, empty));
    PathError(db->Resume());
    Require(Peer::Snapshot(*db).enqueued == before.enqueued, "refused write reserved a ring position");
    Require(Shutdown(*db).value() == ENAMETOOLONG && Peer::Joined(*db),
            "failed Shutdown lost the path error or left native/WAL borrowers alive");
    Require(Shutdown(*db).value() == ENAMETOOLONG, "repeated Shutdown lost the sticky path error");
    Require(Bytes(before.current) == bytes && !fs::exists(path / "wal-10.wal"),
            "failed Shutdown changed retained WAL authority");
    db.reset();
    Require(Bytes(before.current) == bytes, "destruction changed retained WAL authority");

    db = std::make_unique<Database>(config);
    for (const auto& [key, expected] : model) {
        std::vector<uint8_t> value;
        Ok(db->Get({}, key, &value));
        Require(std::string(value.begin(), value.end()) == expected, "recovery lost acknowledged native point");
    }
    std::vector<uint8_t> refused;
    Require(db->Get({}, "refused", &refused).IsNotFound(), "refused point became visible on reopen");
    std::map<std::string, std::string> actual;
    auto iterator = db->NewIterator();
    for (iterator->SeekToFirst(); iterator->Valid(); iterator->Next())
        actual.emplace(iterator->key().ToString(), iterator->value().ToString());
    Ok(iterator->status());
    Require(actual == model, "full reopened native model differs");
    iterator.reset();
    Require(!Shutdown(*db), "healthy recovered database failed Shutdown");
    std::cout << "PASS WAL rotation path refusal abort_policy=" << abort_policy
              << " preserves identity, wakes retained I/O, joins and recovers full model\n";
}
}

int main() {
    const rlimit no_core{0, 0};
    if (setrlimit(RLIMIT_CORE, &no_core) != 0) return 2;
    char pattern[] = "/tmp/axiom-wal-rotation-path-XXXXXX";
    const char* root = mkdtemp(pattern);
    if (!root) return 2;
    try {
        Run(root, false);
        Run(root, true);
        fs::remove_all(root);
        std::cout << "PASS WAL rotation path failure\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << "; retained fixture " << root << '\n';
        return 1;
    }
}
