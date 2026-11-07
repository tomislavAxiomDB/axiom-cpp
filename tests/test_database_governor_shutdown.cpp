#include "database.h"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <future>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <thread>
#include <unistd.h>

namespace axiom {
struct ShutdownTestPeer {
    static void KeepGovernorUnsettled(Database& db) {
        auto* const map = db.trl_map_.get();
        map->StopLevelLoadWorkers();
        auto callback = map->level_load_compaction_ok_;
        map->MarkMergeTransition({}, {0});
        map->StartLevelLoadWorkers(0.0, std::chrono::milliseconds(1),
                                  0.0, 0.05, std::move(callback));
    }
    static void RequireGovernorJoined(const Database& db) {
        if (db.trl_map_->level_load_thread_.joinable())
            throw std::runtime_error("Shutdown left the governor worker running");
    }
    static std::future<bool> HoldGovernorCallbackUntilStop(Database& db) {
        TRLMap* const map = db.trl_map_.get();
        map->StopLevelLoadWorkers();
        // Hold the owner's real callback in its joined worker slot. Release it
        // only after retirement asks that worker to stop, making the lifetime
        // ordering deterministic rather than relying on governor poll timing.
        auto callback = map->level_load_compaction_ok_;
        auto result = std::make_shared<std::promise<bool>>();
        auto future = result->get_future();
        auto entered = std::make_shared<std::promise<void>>();
        auto started = entered->get_future();
        map->level_load_thread_ = std::thread(
            [map, &db, callback = std::move(callback), result, entered] {
                entered->set_value();
                while (!map->level_load_stop_.load(std::memory_order_acquire))
                    std::this_thread::yield();
                const bool owner_alive = db.GetTRLMap() == map;
                // The old reset-before-join order fails the ownership check.
                // Do not knowingly dereference the null map after detecting it.
                result->set_value(owner_alive && callback());
            });
        started.get();
        return future;
    }
    static void Retire(Database& db) { db.RetireTerminalRouting(); }
};
}  // namespace axiom

int main() {
    const char* temporary = std::getenv("TMPDIR");
    std::string root = std::string(temporary ? temporary : "/tmp") +
                       "/axiom-governor-shutdown.XXXXXX";
    if (!mkdtemp(root.data())) return 1;
    try {
        for (bool explicit_retirement : {true, false}) {
            axiom::DatabaseConfig config;
            config.data_directory = root + (explicit_retirement ? "/retire" : "/destroy");
            // Bounded correctness fixture, independent of benchmark profiles.
            config.num_memtables = 1;
            config.adaptive_memtable_shards = false;
            config.max_memtable_size = 256u << 10;
            config.memtable_pipeline_budget_bytes = 8u << 20;
            config.num_flush_threads = 1;
            config.num_compaction_threads = 1;
            config.trlmap_bit_space_power = 12;
            config.disable_wal = true;
            auto db = std::make_unique<axiom::Database>(config);
            // A pending transition deliberately prevents convergence. Shutdown
            // must join the worker without claiming that it reached its target.
            // Post-Shutdown observers cannot poll this immutable false value.
            auto* const map = db->GetTRLMap();
            axiom::ShutdownTestPeer::KeepGovernorUnsettled(*db);
            db->Shutdown();
            axiom::ShutdownTestPeer::RequireGovernorJoined(*db);
            if (map->GovernorSettled())
                throw std::runtime_error("stopped governor falsely reported convergence");
            map->UnmarkMergeTransition({}, {0});
            auto callback = axiom::ShutdownTestPeer::HoldGovernorCallbackUntilStop(*db);
            if (explicit_retirement) axiom::ShutdownTestPeer::Retire(*db);
            else db.reset();
            if (callback.wait_for(std::chrono::seconds(2)) != std::future_status::ready ||
                !callback.get())
                throw std::runtime_error("governor callback outlived its Database routing owner");
        }
        std::filesystem::remove_all(root);
        std::cout << "PASS governor callback joins before owner retirement and destruction\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << "; fixture retained at " << root << '\n';
        return 1;
    }
}
