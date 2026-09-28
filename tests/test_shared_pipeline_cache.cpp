#include "database.h"

#include <array>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <future>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <sys/wait.h>
#include <unistd.h>

namespace {
void Check(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}
std::array<uint8_t, 8> Key(uint64_t n) {
    std::array<uint8_t, 8> key{};
    for (int i = 7; i >= 0; --i) { key[i] = n & 255; n >>= 8; }
    return key;
}
std::vector<uint8_t> Value(uint64_t n, uint8_t version) {
    // Variable widths deliberately exercise overwrite churn, not just fixed
    // records whose logical size hides the obsolete arena allocations.
    std::vector<uint8_t> value(96 + n % 97 + version * 32, version);
    const auto key = Key(n);
    std::copy(key.begin(), key.end(), value.begin());
    return value;
}
void Put(axiom::Database& db, uint64_t n, uint8_t version) {
    const auto key = Key(n); const auto value = Value(n, version);
    Check(!db.Put(key.data(), key.size(), value.data(), value.size()), "Put failed");
}
void Get(axiom::Database& db, uint64_t n, uint8_t version) {
    const auto key = Key(n); std::vector<uint8_t> value; std::error_code ec;
    Check(db.Get(key.data(), key.size(), value, ec) && !ec && value == Value(n, version),
          "Get returned missing, torn or stale bytes");
}
void Scan(axiom::Database& db, uint64_t begin, size_t count, uint8_t version) {
    const auto key = Key(begin); std::vector<axiom::Database::ScanRecord> rows;
    std::error_code ec;
    Check(db.Scan(key.data(), key.size(), count, rows, ec) && !ec && rows.size() == count,
          "scan failed or lost records");
    for (size_t i = 0; i < rows.size(); ++i) {
        const auto expected = Key(begin + i);
        Check(rows[i].key == std::vector<uint8_t>(expected.begin(), expected.end()) &&
              rows[i].value == Value(begin + i, version), "scan returned stale or misordered bytes");
    }
}
void Bound(axiom::Database& db) {
    const auto s = db.GetMemtablePipelineStats();
    Check(s.current_reserved_bytes + s.cache_reserved_bytes <= s.pipeline_budget_bytes,
          "joint memtable/cache bound exceeded");
    Check(s.compaction_workspace_reserved_bytes <=
              s.resident_pipeline_budget_bytes - s.pipeline_budget_bytes,
          "fold workspace partition exceeded");
}
}

namespace axiom {
struct SharedPipelineCacheTestPeer {
    static void FillLoan(Database& db) {
        // Deterministic write-burst fixture: lend all current slack, forcing
        // the next generation to exercise synchronous reclaim.
        db.page_cache_->SetElasticTarget(db.config_.memtable_pipeline_budget_bytes, 0);
    }
    static uint64_t ActiveAllocation(Database& db) {
        std::shared_lock<std::shared_mutex> lock(db.active_set_mutex_);
        return db.CacheMemtableBytes(db.active_memtable_set_.load());
    }
    static bool ReleaseIdle(Database& db) {
        return db.TryReleaseIdleWritePipeline(db.next_sequence_number_.load());
    }
    static MemtableSet* PinActive(Database& db) {
        std::shared_lock<std::shared_mutex> lock(db.active_set_mutex_);
        auto* set = db.active_memtable_set_.load();
        Check(set, "no active set to pin");
        set->AddReader();
        return set;
    }
    static uint64_t NextOrdinal(Database& db) { return db.next_l0_set_ordinal_.load(); }
    static bool HasActive(Database& db) { return db.active_memtable_set_.load() != nullptr; }
    static size_t ActiveReservation(Database& db) {
        std::shared_lock<std::shared_mutex> lock(db.active_set_mutex_);
        auto* set = db.active_memtable_set_.load();
        return set ? set->ResidentBudgetBytes() : 0;
    }
    static bool RetainingTail(Database& db) {
        return db.cache_idle_retained_tail_bytes_.load() != 0;
    }
    static void StopSampler(Database& db) { db.StopPageCacheThread(); }
    static size_t PendingCohort(Database& db) {
        std::lock_guard<std::mutex> lock(db.flush_queue_mutex_);
        return db.coflush_pending_.size();
    }
    static bool RegisteredImmutable(Database& db, MemtableSet* set) {
        std::lock_guard<std::mutex> lock(db.flush_queue_mutex_);
        for (const auto& item : db.flush_queue_) if (item.first == set) return true;
        for (auto* item : db.flushing_sets_) if (item == set) return true;
        return false;
    }
    static bool Prepared(Database& db) {
        std::unique_lock<std::mutex> lock(db.memtable_prepare_mutex_, std::try_to_lock);
        return lock.owns_lock() && db.prepared_memtable_set_ != nullptr;
    }
    static std::vector<MemtableBudgetController::Reservation> FillAdmission(Database& db) {
        // Model other write owners holding the remaining grants. No extra
        // cache or uncharged allocation: exercise the actual saturated gate.
        std::vector<MemtableBudgetController::Reservation> owners;
        for (;;) {
            const auto s = db.memtable_budget_->GetSnapshot();
            if (s.reserved_bytes == s.memtable_limit_bytes) return owners;
            Check(s.memtable_limit_bytes - s.reserved_bytes >= s.minimum_set_bytes,
                  "fixture left a sub-minimum budget remainder");
            owners.push_back(db.memtable_budget_->Reserve(s.memtable_limit_bytes));
        }
    }
};
}

namespace {
void PartialCohortAtFullAdmission(axiom::DatabaseConfig c) {
    using Peer = axiom::SharedPipelineCacheTestPeer;
    c.data_directory += "-partial-cohort";
    c.coalesced_l0_flush = true; c.fused_l0_promotion = false;
    axiom::Database db(c);
    Peer::StopSampler(db); // deterministic policy boundary, no timing trigger
    auto* held = Peer::PinActive(db);
    struct Pin {
        axiom::MemtableSet* set;
        ~Pin() { if (set) set->ReleaseReader(); }
        void Release() { set->ReleaseReader(); set = nullptr; }
    } pin{held};
    const auto ordinal = Peer::NextOrdinal(db);
    uint64_t n = 0;
    while (Peer::NextOrdinal(db) == ordinal && n < 1000000) Put(db, n++, 0);
    Check(Peer::NextOrdinal(db) == ordinal + 1, "fixture did not rotate exactly once");
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while ((Peer::PendingCohort(db) != 1 || !Peer::Prepared(db)) &&
           std::chrono::steady_clock::now() < deadline)
        std::this_thread::yield();
    Check(Peer::PendingCohort(db) == 1 && Peer::Prepared(db),
          "singleton did not wait for a same-generation coflush partner");
    auto owners = Peer::FillAdmission(db);
    const auto full = db.GetMemtablePipelineStats();
    Check(full.current_reserved_bytes == full.pipeline_budget_bytes,
          "fixture did not saturate write admission");
    Check(Peer::ReleaseIdle(db) && Peer::RetainingTail(db),
          "idle boundary discarded partial active tail at full admission");
    // The held reader may block old-owner destruction, but must not prevent
    // publication of the incomplete cohort or a write into the active tail.
    auto writer = std::async(std::launch::async, [&] { Put(db, n, 1); });
    const bool independent = writer.wait_for(std::chrono::seconds(3)) == std::future_status::ready;
    deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (Peer::RegisteredImmutable(db, held) &&
           std::chrono::steady_clock::now() < deadline)
        std::this_thread::yield();
    const bool published = !Peer::RegisteredImmutable(db, held);
    const auto charged = db.GetMemtablePipelineStats().current_reserved_bytes;
    const bool lifetime = charged >= held->ResidentBudgetBytes() + Peer::ActiveReservation(db);
    pin.Release(); // release BEFORE assertions/future joins, including failures
    owners.clear();
    writer.get();
    Check(independent && published && lifetime,
          "partial cohort/pinned reader blocked independent progress or lost its charge");
    Get(db, 0, 0); Get(db, n - 1, 0); Get(db, n, 1); Bound(db);
    db.Shutdown();
    Check(db.GetMemtablePipelineStats().current_reserved_bytes == 0,
          "full-pipeline partial-cohort fixture leaked write reservations");
}
}

int main(int argc, char** argv) {
    ::setenv("AXIOM_WAL_DIRECT", "0", 1);
    ::setenv("AXIOM_WAL_SFR", "0", 1);
    ::setenv("AXIOM_IO_SCHED_MODE", "off", 1);
    char pattern[] = "/tmp/axiom-shared-cache-XXXXXX";
    const char* created = ::mkdtemp(pattern);
    Check(created, "mkdtemp failed");
    const std::filesystem::path path(created);
    struct Cleanup {
        std::filesystem::path path;
        ~Cleanup() { std::error_code ec; std::filesystem::remove_all(path, ec); }
    } cleanup{path};
    try {
        axiom::DatabaseConfig c;
        c.data_directory = (path / "db").string(); c.disable_wal = true;
        bool crash_idle = false;
        bool retain_tail = false;
        for (int i = 1; i < argc; ++i) {
            const std::string arg(argv[i]);
            if (arg == "--wal") c.disable_wal = false;
            else if (arg == "--coflush") c.coalesced_l0_flush = true;
            else if (arg == "--fused") c.fused_l0_promotion = true;
            else if (arg == "--crash-idle") crash_idle = true;
            else if (arg == "--retain-tail") retain_tail = true;
            else throw std::runtime_error("unknown test argument");
        }
        c.num_memtables = 4; c.adaptive_memtable_shards = false;
        c.max_memtable_size = 2u << 20;
        c.memtable_pipeline_budget_bytes = 64u << 20;
        c.resident_pipeline_budget_bytes = 96u << 20;
        c.memtable_expected_entry_bytes = 160;
        c.max_immutable_memtable_sets = 7;
        c.num_flush_threads = 2; c.num_flush_sort_threads = 2;
        c.num_compaction_threads = 1; c.merge_partitions = 2;
        c.size_tiered = true; c.k_l0 = 4;
        c.trlmap_bit_space_power = 18; c.trlmap_lookahead_bits = 16;
        c.trlmap_governor_fpr = 0.05; c.trlmap_governor_fill_target = 0.785;
        c.delayed_write_bytes_per_sec = 0; c.malloc_trim_interval_ms = 0;
        c.page_cache_bytes = 65536; c.page_cache_share_pipeline = true;
        if (retain_tail)
            c.page_cache_idle_tail_policy = axiom::PipelineCachePolicy::IdleTailPolicy::kRetainBounded;
        Check(!(retain_tail && crash_idle),
              "dirty retained WAL-off records have no abrupt-exit durability promise");
        if (retain_tail) PartialCohortAtFullAdmission(c);
        constexpr size_t N = 180000;
        if (crash_idle) {
            // A process exit after the idle flush must not require Shutdown's
            // final ForceFlush to preserve the dirty tail that was released.
            const pid_t child = ::fork();
            Check(child >= 0, "fork failed");
            if (child == 0) {
                axiom::Database db(c);
                for (size_t i = 0; i < N; ++i) Put(db, i, 0);
                const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
                while (db.GetMemtablePipelineStats().current_reserved_bytes &&
                       std::chrono::steady_clock::now() < deadline) {
                    Get(db, N - 1, 0); Bound(db);
                    std::this_thread::sleep_for(std::chrono::milliseconds(2));
                }
                Check(db.GetMemtablePipelineStats().current_reserved_bytes == 0,
                      "idle tail never published before abrupt exit");
                ::_exit(0);  // deliberately skip all database destructors
            }
            int status = 0;
            Check(::waitpid(child, &status, 0) == child && WIFEXITED(status) &&
                  WEXITSTATUS(status) == 0, "idle crash child failed");
            c.page_cache_share_pipeline = false;
            axiom::Database db(c);
            for (size_t i = 0; i < N; i += 31) Get(db, i, 0);
            Get(db, N - 1, 0); Scan(db, N - 100, 100, 0);
            db.Shutdown();
            std::cout << "idle dirty-tail abrupt-exit/reopen passed wal=" << !c.disable_wal << '\n';
            return 0;
        }
        {
            axiom::Database db(c);
            for (size_t i = 0; i < N; ++i) Put(db, i, 0);
            // No ForceFlush: legacy mode drains the dirty tail; bounded mode
            // must drain every sealed cohort without discarding the live tail.
            const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
            uint64_t round = 0;
            while (std::chrono::steady_clock::now() < until) {
                Get(db, (round++ * 7919) % N, 0);
                if (round % 4096 == 0) Bound(db);
            }
            const auto warm = db.GetPageCacheStats();
            Check(warm.elastic_bytes != 0 && warm.elastic_grows != 0 && warm.hits != 0,
                  "real read demand did not grow/use elastic cache");
            const size_t retained_reservation =
                axiom::SharedPipelineCacheTestPeer::ActiveReservation(db);
            if (retain_tail) {
                Check(retained_reservation != 0 &&
                      axiom::SharedPipelineCacheTestPeer::RetainingTail(db) &&
                      db.GetMemtablePipelineStats().current_reserved_bytes == retained_reservation &&
                      db.GetMemtableMemoryStats().prepared_sets == 0 &&
                      db.GetMemtableMemoryStats().immutable_sets == 0,
                      "retained mode lost its tail or stranded immutable/prepared owners");
                Get(db, N - 1, 0);
            } else {
                Check(db.GetMemtablePipelineStats().current_reserved_bytes == 0 &&
                      db.GetMemtableMemoryStats().prepared_sets == 0 &&
                      !axiom::SharedPipelineCacheTestPeer::HasActive(db),
                      "read-only phase retained dirty tail or idle write promises");
            }
            Scan(db, 10, 100, 0);
            axiom::SharedPipelineCacheTestPeer::FillLoan(db);
            Check(db.GetMemtablePipelineStats().cache_reserved_bytes >
                      c.memtable_pipeline_budget_bytes - retained_reservation -
                          axiom::ElasticPageCache::kSlabBytes,
                  "available pipeline slack could not be lent including slab metadata");
            std::atomic<bool> stop{false}, failed{false};
            std::thread reader([&] {
                try {
                    while (!stop.load()) {
                        Get(db, 19, 0); Scan(db, 20, 20, 0); Bound(db);
                    }
                } catch (...) { failed.store(true); }
            });
            std::vector<std::thread> writers;
            for (size_t t = 0; t < 4; ++t) writers.emplace_back([&, t] {
                try {
                    for (size_t i = 1024 + t; i < N; i += 4) {
                        Put(db, i, 1); Get(db, i, 1);
                    }
                } catch (...) { failed.store(true); }
            });
            for (auto& t : writers) t.join();
            stop.store(true); reader.join();
            Check(!failed.load(), "concurrent overwrite/get/scan failed");
            db.ForceFlush();
            for (size_t i = 0; i < N; i += 37) Get(db, i, i < 1024 ? 0 : 1);
            Scan(db, 1024, 100, 1);
            Bound(db);
            // Hold an empty active reader while idle retirement runs. A new
            // writer must still allocate/execute; the held reader prevents only
            // that old owner's destruction, not unrelated active-set progress.
            auto* held = axiom::SharedPipelineCacheTestPeer::PinActive(db);
            const auto ordinal = axiom::SharedPipelineCacheTestPeer::NextOrdinal(db);
            auto retire = std::async(std::launch::async, [&] {
                while (!axiom::SharedPipelineCacheTestPeer::ReleaseIdle(db))
                    std::this_thread::yield();
            });
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            while (axiom::SharedPipelineCacheTestPeer::HasActive(db) &&
                   std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
            const bool unpublished = !axiom::SharedPipelineCacheTestPeer::HasActive(db);
            auto writer = std::async(std::launch::async, [&] { Put(db, N - 1, 1); });
            const bool independent = writer.wait_for(std::chrono::seconds(2)) ==
                                     std::future_status::ready;
            const bool retained = retire.wait_for(std::chrono::milliseconds(10)) ==
                                  std::future_status::timeout;
            held->ReleaseReader();
            retire.get(); writer.get();
            Check(unpublished && independent && retained,
                  "idle retirement violated reader lifetime or blocked independent writer");
            Check(axiom::SharedPipelineCacheTestPeer::NextOrdinal(db) == ordinal,
                  "empty idle/wake created a hole in the L0 generation");
            Get(db, N - 1, 1); Scan(db, 1024, 100, 1); Bound(db);
            const auto pipeline = db.GetMemtablePipelineStats();
            Check(pipeline.cache_reclaims != 0, "write burst never reclaimed a loan");
            // Same-key churn allocates fresh records/values even without
            // growing the logical database. The pressure signal must see it.
            const auto before = axiom::SharedPipelineCacheTestPeer::ActiveAllocation(db);
            for (size_t i = 0; i < 512; ++i) Put(db, N - 1, 1);
            Check(axiom::SharedPipelineCacheTestPeer::ActiveAllocation(db) > before,
                  "update-only memory growth was invisible to the policy");
            db.Shutdown();
            const auto final = db.GetPageCacheStats();
            Check(final.elastic_bytes == 0 && final.floor_bytes == 65536 && final.slots == 16,
                  "shutdown did not drain elastic storage/preserve floor");
            const auto drained = db.GetMemtablePipelineStats();
            Check(drained.current_reserved_bytes == 0 && drained.cache_reserved_bytes == 0,
                  "shutdown retained a pipeline reservation");
            std::cout << "warm_elastic_bytes=" << warm.elastic_bytes
                      << " cache_hits=" << warm.hits
                      << " forced_reclaims=" << pipeline.cache_reclaims
                      << " reclaim_ns=" << pipeline.cache_reclaim_ns << '\n';
        }
        // Reopen with sharing disabled: cache state has no persistence role.
        c.page_cache_share_pipeline = false;
        c.page_cache_idle_tail_policy = axiom::PipelineCachePolicy::IdleTailPolicy::kDrain;
        {
            axiom::Database db(c);
            for (size_t i = 0; i < N; i += 31) Get(db, i, i < 1024 ? 0 : 1);
            Scan(db, 1024, 100, 1);
            Check(db.GetPageCacheStats().elastic_bytes == 0, "disabled mode borrowed bytes");
            db.Shutdown();
        }
        std::cout << "shared pipeline cache database integration passed wal=" << !c.disable_wal
                  << " retain_tail=" << retain_tail << '\n';
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n'; return 1;
    }
}
