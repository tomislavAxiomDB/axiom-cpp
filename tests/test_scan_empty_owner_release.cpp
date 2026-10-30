#include "database.h"
#include "axiom/db.h"
#include "axiom/write_batch.h"
#include "flush_sort_executor.h"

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
#include <shared_mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>
#include <unistd.h>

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
        std::shared_ptr<Database::FdCache> cache;
        Database::FdCache::Key key{};
        Database::FdCache::Ent* entry = nullptr;
        off_t offset = 0;
        ~HeldTarget() { if (entry) cache->Release(key, entry); }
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
        const uint64_t id = md.sstable_ids.empty() ? static_cast<uint64_t>(sst) :
            md.sstable_ids[std::min(sst, md.sstable_ids.size() - 1)];
        out->cache = db.fd_cache_; out->key = {md.fd_cache_incarnation, id};
        out->entry = out->cache->Acquire(out->key, md.bucket_number,
            md.get_sstable_path(page, db.config_.data_directory).c_str());
        if (!out->entry) throw std::runtime_error("target fd acquisition failed");
        out->offset = static_cast<off_t>(md.get_page_offset_in_sstable(page) * 4096);
        return out;
    }
    // Only inspect currently registered sets under their existing list locks.
    // Never retain/dereference their raw addresses after the test starts flush.
    static bool NoMemoryReaders(Database& db) {
        std::shared_lock<std::shared_mutex> active(db.active_set_mutex_);
        std::lock_guard<std::mutex> queue(db.flush_queue_mutex_);
        // Current publication owns one reference per immutable set even with
        // no readers. Extra set references and retired images still count as
        // readers. The held-I/O test below independently requires withdrawal,
        // physical retirement and exact memory-credit release to finish.
        if (db.readable_memory_.RetiredCount() != 0) return false;
        const auto* published = db.readable_memory_.PublishedForWriter();
        const auto has_reader = [&](const MemtableSet* owner) {
            const int publication = published &&
                std::find(published->sets.begin(), published->sets.end(), owner) != published->sets.end();
            return owner->readers_.load(std::memory_order_acquire) != publication;
        };
        const auto* set = db.active_memtable_set_.load(std::memory_order_acquire);
        if (set && has_reader(set)) return false;
        for (const auto& item : db.flush_queue_) if (has_reader(item.first)) return false;
        for (const auto* flushing : db.flushing_sets_) if (has_reader(flushing)) return false;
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
    // Build only the real currently registered source. No shared view or raw
    // set address escapes these existing lifetime locks into the tested call.
    static size_t PrepareView(Database& db, bool merged) {
        std::shared_lock<std::shared_mutex> active(db.active_set_mutex_);
        std::lock_guard<std::mutex> queue(db.flush_queue_mutex_);
        MemtableSet* set = nullptr;
        if (merged) {
            if (!db.flush_queue_.empty()) set = db.flush_queue_.front().first;
            else if (!db.flushing_sets_.empty()) set = db.flushing_sets_.front();
        } else set = db.active_memtable_set_.load(std::memory_order_acquire);
        if (!set) return 0;
        if (merged) {
            const auto view = set->MergedOrder(true);
            return view ? view->entries.size() : 0;
        }
        size_t count = 0;
        for (auto* table : set->GetMemtables()) {
            const size_t published = table->PublishedRecordCount();
            if (published == 0) continue;
            const auto view = table->OrderIndex(published, true);
            if (!view || view->indexed_records != published) return 0;
            count += published;
        }
        return count;
    }
    static FlushSortExecutor& Sorter(Database& db) { return *db.flush_sort_executor_; }
};
} // namespace axiom

namespace {
using Clock = std::chrono::steady_clock;
using Peer = axiom::DatabaseSnapshotTestPeer;
void Require(bool ok, const char* why) { if (!ok) throw std::runtime_error(why); }
void Ok(const axiom::Status& status) { if (!status.ok()) throw std::runtime_error(status.ToString()); }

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
struct Arm {
    explicit Arm(ReadGate& value) { gate.store(&value, std::memory_order_release); }
    ~Arm() { gate.store(nullptr, std::memory_order_release); }
};

// Setup only: real range batches flush immediately. Park the existing sort
// workers before publication, so Scan captures that range owner deterministically.
// Initial disk flush and prepared-owner settling finish BEFORE this gate starts.
class SortHold {
public:
    explicit SortHold(axiom::FlushSortExecutor& executor) : count_(executor.thread_count()) {
        Require(count_ == 2, "fixture needs its two existing sort workers");
        future_ = std::async(std::launch::async, [this, &executor] {
            executor.RunCoordinated(count_, [this](size_t) {
                std::unique_lock<std::mutex> lock(mutex_);
                ++entered_; changed_.notify_all();
                changed_.wait(lock, [this] { return released_; });
            }, [] {});
        });
    }
    bool WaitReady() {
        std::unique_lock<std::mutex> lock(mutex_);
        return changed_.wait_for(lock, std::chrono::seconds(10), [this] { return entered_ == count_; });
    }
    void Release() noexcept {
        std::lock_guard<std::mutex> lock(mutex_); released_ = true; changed_.notify_all();
    }
    void Finish() { Release(); if (future_.valid()) future_.get(); }
    ~SortHold() { Release(); if (future_.valid()) future_.wait(); }
private:
    const size_t count_;
    size_t entered_ = 0;
    bool released_ = false;
    std::mutex mutex_;
    std::condition_variable changed_;
    std::future<void> future_;
};
struct ScanResult {
    axiom::Status status;
    std::vector<std::pair<std::string, std::string>> rows;
};
struct Join {
    ReadGate& held;
    std::unique_ptr<SortHold>& sort;
    std::future<ScanResult>& reader;
    std::future<void>& flusher;
    ~Join() {
        if (sort) sort->Release();
        held.Release();
        if (reader.valid()) reader.wait();
        if (flusher.valid()) flusher.wait();
    }
};
template<class Predicate> bool Until(Predicate predicate) {
    const auto end = Clock::now() + std::chrono::seconds(10);
    do { if (predicate()) return true; std::this_thread::yield(); } while (Clock::now() < end);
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

void FlushWhileScanHeld(const std::string& path, bool ranges, bool reverse,
                        bool merged, bool live) {
    axiom::Database db(Config(path));
    Peer::Pause pause(db);
    const std::string target = "disk/anchor", disk_value(128, 'v'), memory_value(128, 'n');
    const std::string upper = target + std::string(1, '\1');
    // Start positioning MUST retain this key. Only the new directional end
    // check can discard it: forward == exclusive U; reverse strictly below L.
    const std::string outside = reverse ? "disk/anchoq" : upper;
    const std::string write_outside = live ? upper : outside;
    Ok(db.Put({}, target, disk_value)); db.ForceFlush();
    Require(Peer::WaitPrepared(db), "initial prepared successor did not settle");
    auto physical = Peer::Target(db, target);
    const auto budget_before = db.GetMemtablePipelineStats();
    const auto complete_before = Peer::CompleteL0(db), physical_before = Peer::PhysicalL0(db);
    Require(budget_before.immutable_sets == 0 && budget_before.live_reservations == 2 &&
            complete_before == 1 && physical_before == 1 && Peer::NoMemoryReaders(db),
            "initial scan fixture ownership differs");
    ReadGate held(physical->entry->fd, physical->offset); Arm arm(held);
    std::unique_ptr<SortHold> sort;
    std::future<ScanResult> reader;
    std::future<void> flusher;
    axiom::ReadOptions read;
    // This guard precedes every operation that can leave a parked task/future.
    // It releases both setup and read gates before waiting, including failures.
    Join join{held, sort, reader, flusher};
    if (merged) {
        sort = std::make_unique<SortHold>(Peer::Sorter(db));
        Require(sort->WaitReady(), "merged setup did not park both sort workers");
    }
    if (ranges) {
        Require(merged && !live, "range control needs its sealed merged source");
        axiom::WriteBatch batch;
        Ok(batch.DeleteRange(target, upper));
        Ok(batch.Put(write_outside, std::string(1024, 'm')));
        Ok(db.Write(batch));
        // Range publication consumes the prepared image and retires an empty
        // active owner. Observe its ordinary replacement charge without taking
        // a prepare mutex that could later wait on the tested range reader.
        Require(Until([&] {
            const auto state = db.GetMemtablePipelineStats();
            return state.immutable_sets == 1 &&
                   state.live_reservations == budget_before.live_reservations &&
                   state.current_reserved_bytes == budget_before.current_reserved_bytes;
        }), "range setup reservations did not settle");
    } else {
        Ok(db.Put({}, write_outside, std::string(1024, 'm')));
        if (live) Ok(db.Put({}, target, memory_value));
        if (merged) flusher = std::async(std::launch::async, [&] { db.ForceFlush(); });
    }
    const size_t source_records = live ? 2 : 1;
    Require(Until([&] { return Peer::PrepareView(db, merged) == source_records; }),
            "actual indexed/merged source was not fully positioned");
    read.snapshot = db.GetSnapshot();
    read.iterate_lower_bound = axiom::Slice(target);
    read.iterate_upper_bound = axiom::Slice(upper);
    const auto stats_before = db.GetScanStats();
    reader = std::async(std::launch::async, [&] {
        ScanResult result;
        if (reverse) {
            auto iterator = db.NewIterator(read);
            // Live reverse control has head==U and another group==L. Its U
            // group is skipped by the original exclusive-start traversal; a
            // whole-cursor upper cull would incorrectly lose the L group.
            iterator->SeekForPrev(live ? upper : target);
            if (iterator->Valid()) result.rows.emplace_back(iterator->key().ToString(), iterator->value().ToString());
            result.status = iterator->status();
        } else {
            axiom::Database::ScanBuffer out;
            result.status = db.Scan(read, target, 1, &out);
            for (size_t i = 0; i < out.entries.size(); ++i)
                result.rows.emplace_back(std::string(reinterpret_cast<const char*>(out.Key(i)), out.entries[i].key_len),
                                         std::string(reinterpret_cast<const char*>(out.Value(i)), out.entries[i].value_len));
        }
        return result;
    });
    const bool entered = held.WaitEntered();
    const bool retain = ranges || live;
    bool no_readers = false, before_release = false, charged = false, prepared_during = false;
    axiom::Database::MemtablePipelineStats during;
    size_t complete_during = 0, physical_during = 0;
    auto stats_during = db.GetScanStats();
    if (entered) {
        // Original AXIOM_SCAN_URING=0 fallback invokes prepare_memory BEFORE
        // this exact pread. No callback-worker or TLS identity is assumed.
        no_readers = Peer::NoMemoryReaders(db);
        if (sort) sort->Finish(); // No parked setup task may delay progress.
        if (!flusher.valid()) flusher = std::async(std::launch::async, [&] { db.ForceFlush(); });
        if (retain) {
            charged = Until([&] {
                return Peer::UnregisteredButCharged(db) && Peer::PhysicalL0(db) == physical_before + 1;
            });
            before_release = flusher.wait_for(std::chrono::seconds(0)) != std::future_status::ready;
            // A retained immutable + the other ordinary owner fill both 4MiB
            // reservations. NEVER wait for a third prepared owner while held.
        } else {
            before_release = flusher.wait_for(std::chrono::seconds(10)) == std::future_status::ready;
            if (before_release) {
                // Readiness can also mean an exception. Consume successful
                // flush ownership before any capacity-dependent prepare lock.
                flusher.get();
                prepared_during = Peer::WaitPrepared(db);
            }
        }
        during = db.GetMemtablePipelineStats();
        complete_during = Peer::CompleteL0(db); physical_during = Peer::PhysicalL0(db);
        before_release = before_release && reader.wait_for(std::chrono::seconds(0)) != std::future_status::ready;
        stats_during = db.GetScanStats();
    }
    // All assertions about progress/status happen AFTER every real owner joins.
    if (sort) sort->Finish();
    held.Release();
    const auto result = reader.get();
    if (flusher.valid()) flusher.get();
    // Range batches may leave active=null; restore an ordinary point owner
    // after retirement before checking settled active+prepared budget exactly.
    Ok(db.Put({}, write_outside, std::string(1024, 'm')));
    const bool prepared_after = Peer::WaitPrepared(db);
    const auto after = db.GetMemtablePipelineStats();
    Require(entered && held.forwarded.load() == 1 && held.returned.load() == 4096 && result.status.ok(),
            "held scan request did not forward exact real bytes/status");
    Require(stats_during.scans == stats_before.scans + 1 &&
            stats_during.memtable_cursors == stats_before.memtable_cursors + (live ? 1u : 0u),
            "positioned end cull/live cursor preparation differs");
    Require(before_release && no_readers == !retain,
            "bounded-empty/range/live reader lifetime differs");
    if (retain) {
        Require(charged && during.immutable_sets == 1 &&
                during.live_reservations == budget_before.live_reservations &&
                during.current_reserved_bytes == budget_before.current_reserved_bytes &&
                complete_during == complete_before && physical_during == physical_before + 1,
                "required range/live owner lost exact charge or completed L0 early");
    } else {
        Require(prepared_during && during.immutable_sets == 0 &&
                during.live_reservations == budget_before.live_reservations &&
                during.current_reserved_bytes == budget_before.current_reserved_bytes &&
                complete_during == complete_before + 1 && physical_during == physical_before + 1,
                "bounded-empty owner prevented exact flush/budget/L0 progress");
    }
    const auto model = ranges ? std::vector<std::pair<std::string, std::string>>{} :
        std::vector<std::pair<std::string, std::string>>{{target, live ? memory_value : disk_value}};
    Require(result.rows == model, "held bounded scan bytes differ from independent model");
    Require(prepared_after && after.immutable_sets == 0 &&
            after.live_reservations == budget_before.live_reservations &&
            after.current_reserved_bytes == budget_before.current_reserved_bytes &&
            Peer::CompleteL0(db) == complete_before + 1 && Peer::NoMemoryReaders(db),
            "scan owners/budget/L0 did not settle after release");
    axiom::Database::ScanBuffer final;
    Ok(db.Scan(read, target, 1, &final));
    std::vector<std::pair<std::string, std::string>> final_rows;
    for (size_t i = 0; i < final.entries.size(); ++i)
        final_rows.emplace_back(std::string(reinterpret_cast<const char*>(final.Key(i)), final.entries[i].key_len),
                                std::string(reinterpret_cast<const char*>(final.Value(i)), final.entries[i].value_len));
    Require(final_rows == model, "post-flush snapshot model differs");
    std::cout << "scan-empty-owner-release direction=" << (reverse ? "reverse" : "forward")
              << " view=" << (merged ? "merged" : "indexed")
              << " range-control=" << (ranges ? 1 : 0) << " live-control=" << (live ? 1 : 0)
              << " held-pread=4096 memory-readers=" << (no_readers ? 0 : 1)
              << " immutable-during=" << during.immutable_sets << " reservations-during=" << during.live_reservations
              << " complete-L0-before=" << complete_before << " complete-L0-during=" << complete_during << '\n';
}
} // namespace

extern "C" ssize_t __real_pread(int, void*, size_t, off_t);
extern "C" ssize_t __wrap_pread(int fd, void* buffer, size_t bytes, off_t offset) {
    ReadGate* held = gate.load(std::memory_order_acquire);
    const int incoming_errno = errno;
    const bool selected = held && held->Hold(fd, bytes, offset);
    errno = incoming_errno;
    const ssize_t result = __real_pread(fd, buffer, bytes, offset);
    const int result_errno = errno;
    if (selected) { held->forwarded.fetch_add(1); held->returned.store(result); }
    errno = result_errno; return result;
}
int main(int argc, char**) {
    struct TerminalPools {
        ~TerminalPools() { axiom::MemtablePool::Instance().SetCapCount(0); axiom::SlabPool::Instance().SetRetentionCap(0); }
    } terminal;
    const auto root = (std::filesystem::temp_directory_path() /
        ("axiom-scan-empty-owner-" + std::to_string(::getpid()))).string();
    try {
        Require(argc == 1, "usage: test_scan_empty_owner_release");
        Require(::setenv("AXIOM_SCAN_URING", "0", 1) == 0, "fixture scan fallback setup failed");
        for (const bool reverse : {false, true}) {
            for (const bool merged : {false, true}) {
                const std::string path = root + (reverse ? "-reverse" : "-forward") + (merged ? "-merged" : "-indexed");
                FlushWhileScanHeld(path, false, reverse, merged, false); std::filesystem::remove_all(path);
            }
            const std::string range_path = root + (reverse ? "-reverse-range" : "-forward-range");
            FlushWhileScanHeld(range_path, true, reverse, true, false); std::filesystem::remove_all(range_path);
            const std::string live_path = root + (reverse ? "-reverse-live" : "-forward-live");
            FlushWhileScanHeld(live_path, false, reverse, false, true); std::filesystem::remove_all(live_path);
        }
        std::cout << "scan-empty-owner-release: PASS\n"; return 0;
    } catch (const std::exception& error) {
        std::cerr << "scan-empty-owner-release: FAIL: " << error.what() << '\n'; return 1;
    }
}
