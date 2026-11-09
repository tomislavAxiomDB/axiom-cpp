#include "database.h"
#include "axiom/db.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <future>
#include <iostream>
#include <memory>
#include <mutex>
#include <new>
#include <shared_mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>
#include <unistd.h>

namespace {
thread_local bool track_read_allocations = false;
thread_local size_t read_allocations = 0;
}
void* operator new(std::size_t bytes) {
    if (track_read_allocations) ++read_allocations;
    if (void* result = std::malloc(bytes ? bytes : 1)) return result;
    throw std::bad_alloc();
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void* operator new[](std::size_t bytes) { return ::operator new(bytes); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t) noexcept { std::free(p); }

namespace axiom {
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
    struct HeldTarget {
        std::shared_ptr<const BucketMetadata> metadata;
        int descriptor = -1;
        off_t offset = 0;
    };
    static std::unique_ptr<HeldTarget> Target(Database& db, const std::string& key) {
        auto out = std::make_unique<HeldTarget>();
        std::vector<uint8_t> bytes(key.begin(), key.end());
        size_t page = SIZE_MAX;
        {
            std::shared_lock<std::shared_mutex> lock(db.bucket_metadata_mutex_);
            if (db.bucket_metadata_.size() != 1) throw std::runtime_error("need exactly one initial disk run");
            out->metadata = db.bucket_metadata_.begin()->second;
            page = out->metadata->find_candidate_page(bytes);
        }
        if (page == SIZE_MAX) throw std::runtime_error("target has no real candidate page");
        const auto& md = *out->metadata;
        const size_t sst = page / BucketMetadata::PAGES_PER_SSTABLE;
        const size_t position = md.sstable_ids.empty() ? sst :
            std::min(sst, md.sstable_ids.size() - 1);
        out->descriptor = md.physical_view ? md.physical_view->ReadHandle(position) : -1;
        if (out->descriptor < 0) throw std::runtime_error("target has no published descriptor");
        out->offset = static_cast<off_t>(md.get_page_offset_in_sstable(page) * 4096);
        return out;
    }
    // Only inspect currently registered sets under their existing list locks.
    // Never retain/dereference their raw addresses after the test starts flush.
    static bool NoMemoryReaders(Database& db) {
        std::shared_lock<std::shared_mutex> active(db.active_set_mutex_);
        std::lock_guard<std::mutex> queue(db.flush_queue_mutex_);
        const auto* set = db.active_memtable_set_.load(std::memory_order_acquire);
        if (set && set->HasReaders()) return false;
        for (const auto& item : db.flush_queue_) if (item.first->HasReaders()) return false;
        for (const auto* flushing : db.flushing_sets_) if (flushing->HasReaders()) return false;
        return true;
    }
    static size_t CompleteL0(Database& db) {
        return db.bucket_id_allocator_->GetCompleteRunsInTier(0).size();
    }
    static size_t PhysicalL0(Database& db) {
        return db.bucket_id_allocator_->GetPhysicalRunCountInTier(0);
    }
    static bool UnregisteredButCharged(Database& db) {
        bool absent;
        {
            std::lock_guard<std::mutex> queue(db.flush_queue_mutex_);
            absent = db.flush_queue_.empty() && db.flushing_sets_.empty();
        }
        return absent && db.immutable_memtable_sets_.load(std::memory_order_acquire) != 0;
    }
    static bool WaitPrepared(Database& db) {
        // Finish any active rotation before accepting its prepared successor.
        std::shared_lock<std::shared_mutex> active(db.active_set_mutex_);
        std::unique_lock<std::mutex> lock(db.memtable_prepare_mutex_);
        const auto ready = [&] {
            return db.memtable_prepare_error_ || db.memtable_prepare_stop_ ||
                (db.prepared_memtable_set_ && !db.memtable_prepare_requested_ &&
                 db.prepared_memtable_set_bytes_ == db.requested_memtable_set_bytes_ &&
                 db.prepared_memtable_shards_ == db.requested_memtable_shards_);
        };
        return db.memtable_prepare_cv_.wait_for(lock, std::chrono::seconds(10), ready) &&
            !db.memtable_prepare_error_ && !db.memtable_prepare_stop_;
    }
};
} // namespace axiom

namespace {
using Clock = std::chrono::steady_clock;
using Peer = axiom::DatabaseSnapshotTestPeer;
void Require(bool ok, const char* why) { if (!ok) throw std::runtime_error(why); }
void Ok(const axiom::Status& status) { if (!status.ok()) throw std::runtime_error(status.ToString()); }
std::string Text(const std::vector<uint8_t>& bytes) { return {bytes.begin(), bytes.end()}; }

// Fixture-only interception holds one unchanged pread invocation. No byte,
// error or success result is fabricated: release forwards its exact arguments.
struct ReadGate {
    const int fd;
    const off_t offset;
    std::mutex mutex;
    std::condition_variable changed;
    bool entered = false, released = false;
    std::atomic<size_t> forwarded{0};
    std::atomic<ssize_t> returned{-2};
    ReadGate(int input, off_t at) : fd(input), offset(at) {}
    bool Hold(int input, size_t bytes, off_t at) {
        if (input != fd || bytes != 4096 || at != offset) return false;
        std::unique_lock<std::mutex> lock(mutex);
        if (entered) return false;
        entered = true; changed.notify_all();
        changed.wait(lock, [&] { return released; });
        return true;
    }
    bool WaitEntered() {
        std::unique_lock<std::mutex> lock(mutex);
        return changed.wait_for(lock, std::chrono::seconds(10), [&] { return entered; });
    }
    void Release() noexcept {
        std::lock_guard<std::mutex> lock(mutex); released = true; changed.notify_all();
    }
};
std::atomic<ReadGate*> gate{nullptr};
thread_local bool read_lane = false;
struct Arm {
    explicit Arm(ReadGate& value) { gate.store(&value, std::memory_order_release); }
    ~Arm() { gate.store(nullptr, std::memory_order_release); }
};
struct ReadResult { axiom::Status status; std::vector<uint8_t> value; };
struct Join {
    ReadGate& held;
    std::future<ReadResult>& reader;
    std::future<void>& flusher;
    ~Join() {
        held.Release();
        if (reader.valid()) reader.wait();
        if (flusher.valid()) flusher.wait();
    }
};
template<class Predicate> bool Until(Predicate predicate) {
    const auto end = Clock::now() + std::chrono::seconds(10);
    do {
        if (predicate()) return true;
        std::this_thread::yield();
    } while (Clock::now() < end);
    return predicate();
}
axiom::DatabaseConfig Config(const std::string& path) {
    // Isolated correctness geometry; representative settings never change.
    axiom::DatabaseConfig c; c.data_directory = path; c.disable_wal = true;
    c.size_tiered = true; c.rolling_bottom = true; c.num_memtables = 2;
    c.adaptive_memtable_shards = false; c.max_memtable_size = 256u << 10;
    c.memtable_pipeline_budget_bytes = 8u << 20; c.memtable_expected_entry_bytes = 64;
    c.num_flush_threads = 2; c.num_flush_sort_threads = 2; c.num_compaction_threads = 2;
    c.merge_partitions = 4; c.chunk_num_pages = 1; c.k_l0 = 16; c.k_general = 16;
    c.l0_max_generations = 4; c.trlmap_bit_space_power = 12; c.trlmap_lookahead_bits = 8;
    c.delayed_write_bytes_per_sec = 0; c.malloc_trim_interval_ms = 0; return c;
}
void MemoryReadsReuseCaller(const std::string& path) {
    axiom::Database db(Config(path));
    const std::string key = "memory/winner", first(512, 'a'), last(512, 'z');
    Ok(db.Put({}, key, first));
    axiom::ReadOptions old{db.GetSnapshot()};
    Ok(db.Put({}, key, last));
    std::vector<uint8_t> value;
    value.reserve(last.size());
    for (size_t i = 0; i < 10; ++i) Ok(db.Get({}, key, &value));
    const auto* storage = value.data();
    read_allocations = 0;
    bool correct = true;
    track_read_allocations = true;
    for (size_t i = 0; i < 1000; ++i) {
        const auto status = db.Get({}, key, &value);
        correct = correct && status.ok() && value.data() == storage &&
            value.size() == last.size() && std::equal(value.begin(), value.end(), last.begin());
    }
    track_read_allocations = false;
    Require(correct && read_allocations == 0,
            "memory-only Gets copied through temporary allocations or changed caller storage");
    Ok(db.Get(old, key, &value));
    Require(Text(value) == first, "winner borrowing changed snapshot history");
    Ok(db.Delete({}, key));
    Require(db.Get({}, key, &value).IsNotFound() && value.empty(),
            "borrowed tombstone returned a value");
    Ok(db.Get(old, key, &value));
    Require(Text(value) == first, "deletion changed the retained snapshot");
    std::cout << "memory-only point reads=1000 allocations=0 caller-storage=reused\n";
}
void FlushWhileReadHeld(const std::string& path, bool expect_retained) {
    axiom::Database db(Config(path));
    Peer::Pause pause(db); // Before either tiny flush; all later owners die first.
    const std::string target = "disk/anchor", expected(128, 'v');
    Ok(db.Put({}, target, expected)); db.ForceFlush();
    axiom::ReadOptions old{db.GetSnapshot()};
    auto physical = Peer::Target(db, target);
    const auto complete_before = Peer::CompleteL0(db);
    const auto physical_before = Peer::PhysicalL0(db);
    Ok(db.Put({}, "memory/unrelated", std::string(1024, 'm')));
    Require(Peer::WaitPrepared(db), "fixture prepared successor did not settle");
    const auto budget_before = db.GetMemtablePipelineStats();
    Require(budget_before.immutable_sets == 0 && budget_before.live_reservations == 2 &&
            complete_before == 1 && physical_before == 1 && Peer::NoMemoryReaders(db),
            "fixture initial ownership geometry differs");
    ReadGate held(physical->descriptor, physical->offset); Arm arm(held);
    std::future<ReadResult> reader = std::async(std::launch::async, [&] {
        struct Lane { Lane() { read_lane = true; } ~Lane() { read_lane = false; } } lane;
        ReadResult out; out.status = db.Get(old, target, &out.value); return out;
    });
    std::future<void> flusher;
    Join join{held, reader, flusher};
    const bool entered = held.WaitEntered();
    bool no_readers = false, before_release = false, charged_retirement = false;
    bool prepared_during = false;
    axiom::Database::MemtablePipelineStats during;
    size_t complete_during = 0, physical_during = 0;
    if (entered) {
        no_readers = Peer::NoMemoryReaders(db);
        flusher = std::async(std::launch::async, [&] { db.ForceFlush(); });
        if (expect_retained) {
            charged_retirement = Until([&] {
                return Peer::UnregisteredButCharged(db) && Peer::PhysicalL0(db) == physical_before + 1;
            });
            before_release = flusher.wait_for(std::chrono::seconds(0)) != std::future_status::ready;
        } else {
            before_release = flusher.wait_for(std::chrono::seconds(10)) == std::future_status::ready;
        }
        // A retained reader exhausts the two-set budget: waiting for a third
        // prepared owner here would deadlock before this fixture releases I/O.
        if (!expect_retained) prepared_during = Peer::WaitPrepared(db);
        during = db.GetMemtablePipelineStats();
        complete_during = Peer::CompleteL0(db); physical_during = Peer::PhysicalL0(db);
        before_release = before_release && reader.wait_for(std::chrono::seconds(0)) != std::future_status::ready;
    }
    // Every failure releases the held call and joins both owners BEFORE Require.
    held.Release();
    const auto result = reader.get();
    if (flusher.valid()) flusher.get();
    const bool prepared_after = Peer::WaitPrepared(db);
    const auto after = db.GetMemtablePipelineStats();
    Require(entered && held.forwarded.load() == 1 && held.returned.load() == 4096 &&
            result.status.ok() && Text(result.value) == expected,
            "held scalar request did not forward exact real bytes");
    Require(before_release && no_readers == !expect_retained,
            "scalar memory reader lifetime differs from selected mode");
    Require((expect_retained || prepared_during) && prepared_after,
            "prepared successor did not settle around flush retirement");
    if (expect_retained) {
        Require(charged_retirement && during.immutable_sets == 1 &&
                during.live_reservations == budget_before.live_reservations &&
                during.current_reserved_bytes == budget_before.current_reserved_bytes &&
                complete_during == complete_before && physical_during == physical_before + 1,
                "baseline did not expose reader-blocked credits and L0 eligibility");
    } else {
        Require(during.immutable_sets == 0 && during.live_reservations == budget_before.live_reservations &&
                during.current_reserved_bytes == budget_before.current_reserved_bytes &&
                complete_during == complete_before + 1 && physical_during == physical_before + 1,
                "flush credits or L0 eligibility depended on unrelated scalar I/O");
    }
    Require(after.immutable_sets == 0 && after.live_reservations == budget_before.live_reservations &&
            after.current_reserved_bytes == budget_before.current_reserved_bytes &&
            Peer::CompleteL0(db) == complete_before + 1 && Peer::NoMemoryReaders(db),
            "post-release ownership/credits did not settle exactly");
    std::vector<uint8_t> memory; Ok(db.Get({}, "memory/unrelated", &memory));
    Require(Text(memory) == std::string(1024, 'm'), "concurrent flush lost memory value");
    std::cout << "point-read-owner-release held-pread=4096 memory-readers=" << (no_readers ? 0 : 1)
              << " immutable-during=" << during.immutable_sets << " reservations-during=" << during.live_reservations
              << " complete-L0-before=" << complete_before << " complete-L0-during=" << complete_during << '\n';
}
class Append final : public axiom::MergeOperator {
public:
    const char* Name() const override { return "point-owner-release.append.v1"; }
    axiom::Status PartialMerge(axiom::Slice, axiom::Slice older, axiom::Slice newer,
                              std::vector<uint8_t>* out) const override {
        out->clear();
        if (!older.empty()) out->insert(out->end(), older.data(), older.data() + older.size());
        if (!newer.empty()) out->insert(out->end(), newer.data(), newer.data() + newer.size());
        return {};
    }
    axiom::Status FullMerge(axiom::Slice key, const axiom::Slice* base, axiom::Slice operand,
                           std::vector<uint8_t>* out) const override {
        return PartialMerge(key, base ? *base : axiom::Slice{}, operand, out);
    }
};
void SnapshotRangeMergeReopen(const std::string& path) {
    axiom::Options options; options.disable_wal = true; options.memory_budget_bytes = 8u << 20;
    options.memtable_shards = 2; options.adaptive_memtable_shards = false; options.memtable_bytes = 256u << 10;
    options.flush_threads = 2; options.compaction_threads = 2; options.k_l0 = 16; options.k_general = 16;
    options.routing_bits = 12; options.merge_operators["default"] = std::make_shared<Append>();
    std::unique_ptr<axiom::DB> db; Ok(axiom::DB::Open(options, path, &db));
    for (const auto& key : {"a", "b", "c", "merge", "deleted"}) Ok(db->Put({}, key, "base"));
    Ok(db->Flush()); axiom::ReadOptions old{db->GetSnapshot()};
    Ok(db->DeleteRange({}, "a", "d")); Ok(db->Put({}, "b", "after-range"));
    Ok(db->Merge({}, "merge", "-operand")); Ok(db->Delete({}, "deleted"));
    const auto check = [&](const axiom::ReadOptions& read, bool historical) {
        for (const auto& key : {"a", "b", "c", "merge", "deleted", "absent"}) {
            std::vector<uint8_t> value{255}; const auto status = db->Get(read, key, &value);
            const bool present = std::string(key) != "absent" &&
                (historical || std::string(key) == "b" || std::string(key) == "merge");
            Require(present ? status.ok() : status.IsNotFound(), "scalar snapshot/range/delete presence differs");
            const std::string expected = historical ? "base" : std::string(key) == "b" ? "after-range" : "base-operand";
            Require(present ? Text(value) == expected : value.empty(), "scalar copied winner/merge bytes differ");
        }
    };
    check(old, true); check({}, false); Ok(db->Flush()); check(old, true); check({}, false);
    old.snapshot = {}; Ok(db->Close()); Ok(axiom::DB::Open(options, path, &db)); check({}, false); Ok(db->Close());
}
} // namespace

extern "C" ssize_t __real_pread(int, void*, size_t, off_t);
extern "C" ssize_t __wrap_pread(int fd, void* buffer, size_t bytes, off_t offset) {
    ReadGate* held = gate.load(std::memory_order_acquire);
    const int incoming_errno = errno;
    const bool selected = held && read_lane && held->Hold(fd, bytes, offset);
    errno = incoming_errno;
    const ssize_t result = __real_pread(fd, buffer, bytes, offset);
    const int result_errno = errno;
    if (selected) { held->forwarded.fetch_add(1); held->returned.store(result); }
    errno = result_errno; return result;
}
int main(int argc, char** argv) {
    struct TerminalPools {
        ~TerminalPools() {
            axiom::MemtablePool::Instance().SetCapCount(0);
            axiom::SlabPool::Instance().SetRetentionCap(0);
        }
    } terminal;
    const auto root = (std::filesystem::temp_directory_path() /
        ("axiom-point-owner-release-" + std::to_string(::getpid()))).string();
    try {
        const bool retained = argc == 2 && std::string(argv[1]) == "--expect-retained";
        Require(argc == 1 || retained, "usage: test_point_read_owner_release [--expect-retained]");
        Require(::setenv("AXIOM_URING_READ", "0", 1) == 0, "fixture scalar pread setup failed");
        if (!retained) MemoryReadsReuseCaller(root + "-memory");
        FlushWhileReadHeld(root + "-progress", retained);
        SnapshotRangeMergeReopen(root + "-semantics");
        std::filesystem::remove_all(root + "-progress"); std::filesystem::remove_all(root + "-semantics");
        std::filesystem::remove_all(root + "-memory");
        std::cout << (retained ? "point-read-owner-release BASELINE_RETAINED: PASS\n" : "point-read-owner-release: PASS\n");
        return 0;
    } catch (const std::exception& error) {
        track_read_allocations = false;
        std::cerr << "point-read-owner-release: FAIL: " << error.what() << '\n'; return 1;
    }
}
