// Scan-funded fold: with the write path quiet and sustained useful scans, tiers
// resting at 2..K runs may merge down without waiting for upstream demand,
// the number of live runs must fall, and every key must still be served with
// its newest version through range scans (model-checked) afterwards.
#include "database.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <map>
#include <random>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include <unistd.h>

namespace axiom {
struct ScanFoldPolicyTestPeer {
    static bool PauseOptional(Database& db, bool paused) {
        // Same order as idle-close admission: exclude an already-started close
        // before changing the fixture's admission barrier.
        std::lock_guard<std::shared_mutex> active(db.active_set_mutex_);
        std::lock_guard<std::mutex> claim(db.compacting_mutex_);
        const bool previous = db.optional_compaction_closed_.exchange(paused, std::memory_order_acq_rel);
        if (!paused) db.compaction_cv_.notify_all();
        return previous;
    }
    static size_t OpenL0Runs(Database& db) {
        std::shared_lock<std::shared_mutex> lock(db.active_set_mutex_);
        const auto* active = db.active_memtable_set_.load(std::memory_order_relaxed);
        if (!active) return 0;
        const auto generation = active->L0GenerationSeq();
        const auto runs = db.bucket_id_allocator_->GetCompleteRunsInTier(0);
        return std::count_if(runs.begin(), runs.end(), [&](const auto& run) {
            return run.generation_seq && *run.generation_seq == generation;
        });
    }
};
}

namespace {

using Key = std::vector<uint8_t>;
using Model = std::map<Key, std::vector<uint8_t>>;

struct OptionalSetupPause {
    axiom::Database& db;
    bool previous;
    bool held = true;
    explicit OptionalSetupPause(axiom::Database& database)
        : db(database), previous(axiom::ScanFoldPolicyTestPeer::PauseOptional(db, true)) {}
    void Release() {
        if (!held) return;
        axiom::ScanFoldPolicyTestPeer::PauseOptional(db, previous);
        held = false;
    }
    ~OptionalSetupPause() { Release(); }
};

Key EncodeKey(uint64_t value) {
    Key bytes(8);
    for (size_t i = 0; i < bytes.size(); ++i) {
        bytes[bytes.size() - 1 - i] = static_cast<uint8_t>(value);
        value >>= 8;
    }
    return bytes;
}

std::vector<uint8_t> MakeValue(uint64_t key, uint64_t version, size_t len) {
    std::vector<uint8_t> v(len);
    for (size_t i = 0; i < len; ++i)
        v[i] = static_cast<uint8_t>((key * 131 + version * 17 + i) & 0xFF);
    return v;
}

bool CheckScan(axiom::Database& db, const Model& model, const Key& start,
               size_t limit, const char* label) {
    std::vector<axiom::Database::ScanRecord> got;
    std::error_code ec;
    if (!db.Scan(start.empty() ? nullptr : start.data(), start.size(), limit, got, ec)) {
        std::cerr << label << ": Scan failed: " << ec.message() << '\n';
        return false;
    }
    std::vector<std::pair<Key, std::vector<uint8_t>>> want;
    for (auto it = model.lower_bound(start); it != model.end() && want.size() < limit; ++it)
        want.push_back(*it);
    if (got.size() != want.size()) {
        std::cerr << label << ": count mismatch got=" << got.size()
                  << " want=" << want.size() << '\n';
        return false;
    }
    for (size_t i = 0; i < got.size(); ++i) {
        if (got[i].key != want[i].first || got[i].value != want[i].second) {
            std::cerr << label << ": record mismatch at " << i << '\n';
            return false;
        }
    }
    return true;
}

bool CheckMany(axiom::Database& db, const Model& model, std::mt19937_64& rng,
               uint64_t key_space, const char* label) {
    for (int i = 0; i < 300; ++i) {
        const uint64_t k = rng() % (key_space + 16);
        const size_t limit = 1 + rng() % 120;
        if (!CheckScan(db, model, EncodeKey(k), limit, label)) return false;
    }
    return CheckScan(db, model, Key{}, model.size() + 5, label);
}

// Distinct live buckets (= runs) by file name: bucket-<n>-<i>.sst.
size_t LiveRuns(const std::filesystem::path& dir) {
    std::set<std::string> buckets;
    for (const auto& e : std::filesystem::directory_iterator(dir)) {
        const std::string name = e.path().filename().string();
        if (name.size() < 5 || name.compare(name.size() - 4, 4, ".sst") != 0) continue;
        const size_t dash = name.find('-', 7);   // after "bucket-"
        if (dash == std::string::npos) continue;
        buckets.insert(name.substr(0, dash));
    }
    return buckets.size();
}

}  // namespace

int main() {
    ::setenv("AXIOM_WAL_DIRECT", "0", 1);
    ::setenv("AXIOM_WAL_SFR", "0", 1);
    ::setenv("AXIOM_TRLMAP_LAZY_SEGS", "1", 1);
    const std::filesystem::path dir =
        std::filesystem::temp_directory_path() /
        ("axiom-idle-fold-" + std::to_string(::getpid()));
    struct Cleanup {
        std::filesystem::path path;
        ~Cleanup() { std::error_code e; std::filesystem::remove_all(path, e); }
    } cleanup{dir};
    std::error_code rm;
    std::filesystem::remove_all(dir, rm);

    axiom::DatabaseConfig c;
    c.data_directory = dir.string();
    c.disable_wal = true;
    c.size_tiered = true;
    c.fixed_run_size = true;
    c.align_small_records = true;
    c.k_l0 = 4;
    c.k_general = 4;
    c.l0_max_generations = 4;
    c.num_memtables = 4;
    c.adaptive_memtable_shards = false;
    c.max_memtable_size = 256u << 10;
    c.memtable_pipeline_budget_bytes = 8u << 20;
    c.memtable_expected_entry_bytes = 64;
    c.max_immutable_memtable_sets = 2;
    c.flush_backlog_slowdown_sets = 1;
    c.fold_idle_ms = 300;
    c.fold_min_runs = 2;
    c.fold_l0_min_runs = 2;

    const uint64_t key_space = 400000;
    const size_t value_len = 120;
    std::mt19937_64 rng(0xf01d);
    Model model;
    {
        axiom::Database db(c);
        // Write until the tree has >= 4 tiers and some middle tier (not L0, not
        // the penultimate) rests at >= 2 complete runs: exactly the shape a
        // demand-driven scheduler leaves behind and the fold is meant to clear.
        uint64_t written = 0;
        bool shaped = false;
        for (int chunk = 0; chunk < 400 && !shaped; ++chunk) {
            for (int j = 0; j < 5000; ++j, ++written) {
                const uint64_t key = (written < key_space) ? written : rng() % key_space;
                const Key k = EncodeKey(key);
                const auto v = MakeValue(key, written, value_len);
                if (db.Put(k.data(), k.size(), v.data(), v.size())) {
                    std::cerr << "Put failed at " << written << '\n';
                    return 1;
                }
                model[k] = v;
            }
            db.ForceFlush();
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            const auto tiers = db.RunsPerTier();
            for (size_t t = 1; t + 2 < tiers.size(); ++t)
                if (tiers[t] >= 2) shaped = true;
        }
        {
            const auto tiers = db.RunsPerTier();
            std::cout << "written=" << written << " runs_per_tier=";
            for (size_t t = 0; t < tiers.size(); ++t) std::cout << (t ? "," : "") << tiers[t];
            std::cout << '\n';
            if (!shaped) { std::cerr << "could not reach a foldable shape\n"; return 1; }
        }
        db.ForceFlush();
        if (!CheckMany(db, model, rng, key_space, "before-fold")) return 1;
        const size_t runs_before = LiveRuns(dir);
        const uint64_t folds_before = db.IdleFolds();

        // Leave writes idle, but keep useful scans arriving to fund coalescing.
        // Stop when the
        // fold count has been stable for a while (folds cascade: T1 -> T2 may
        // fill T2 and trigger another fold), with a hard cap.
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
        uint64_t last = db.IdleFolds();
        auto last_change = std::chrono::steady_clock::now();
        while (std::chrono::steady_clock::now() < deadline) {
            if (!CheckScan(db, model, EncodeKey(rng() % key_space), 100, "funding-fold")) return 1;
            const uint64_t now = db.IdleFolds();
            if (now != last) { last = now; last_change = std::chrono::steady_clock::now(); }
            else if (now > folds_before &&
                     std::chrono::steady_clock::now() - last_change > std::chrono::seconds(3))
                break;
        }
        const uint64_t folds = db.IdleFolds() - folds_before;
        const size_t runs_after = LiveRuns(dir);
        std::cout << "idle folds=" << folds << " live runs " << runs_before
                  << " -> " << runs_after << '\n';
        if (folds == 0) {
            std::cerr << "no idle fold fired (runs=" << runs_before << ")\n";
            return 1;
        }
        if (runs_after >= runs_before) {
            std::cerr << "idle folds did not reduce live runs\n";
            return 1;
        }
        if (!CheckMany(db, model, rng, key_space, "after-fold")) return 1;

        // Idle L0 close: leave >= fold_l0_min_runs flushed runs in the OPEN L0
        // generation plus some unflushed records in the active set, go idle,
        // and expect the generation to be completed (active set sealed with a
        // spanning flush) and promoted, i.e. L0 drains to zero runs.
        {
            OptionalSetupPause setup(db);
            const auto settle = std::chrono::steady_clock::now() + std::chrono::seconds(60);
            while (!db.CompactionQuiescent() && std::chrono::steady_clock::now() < settle)
                std::this_thread::yield();
            if (!db.CompactionQuiescent()) { std::cerr << "L0 setup did not settle\n"; return 1; }
            const auto before = db.RunsPerTier();
            const uint64_t closes_before = db.IdleL0Closes();
            size_t flushed = 0;
            while (axiom::ScanFoldPolicyTestPeer::OpenL0Runs(db) < c.fold_l0_min_runs &&
                   flushed < 2 * c.k_l0) {
                for (int j = 0; j < 2000; ++j, ++written) {
                    const uint64_t key = rng() % key_space;
                    const Key k = EncodeKey(key);
                    const auto v = MakeValue(key, written, value_len);
                    if (db.Put(k.data(), k.size(), v.data(), v.size())) return 1;
                    model[k] = v;
                }
                db.ForceFlush();
                ++flushed;
            }
            for (int j = 0; j < 500; ++j, ++written) {   // unflushed records in the active set
                const uint64_t key = rng() % key_space;
                const Key k = EncodeKey(key);
                const auto v = MakeValue(key, written, value_len);
                if (db.Put(k.data(), k.size(), v.data(), v.size())) return 1;
                model[k] = v;
            }
            const auto shaped_l0 = db.RunsPerTier();
            std::cout << "l0 before close: runs_per_tier[0]=" << (shaped_l0.empty() ? 0 : shaped_l0[0])
                      << " (was " << (before.empty() ? 0 : before[0]) << ")\n";
            if (axiom::ScanFoldPolicyTestPeer::OpenL0Runs(db) < c.fold_l0_min_runs) {
                std::cerr << "L0 setup did not establish the intended open generation\n"; return 1;
            }
            // Deliberately span the quiet period while setup owns admission.
            // The previous fixture could close here, then flush later writes
            // into a new one-run generation that is correctly ineligible.
            std::this_thread::sleep_for(std::chrono::milliseconds(c.fold_idle_ms + 1));
            if (db.IdleL0Closes() != closes_before) {
                std::cerr << "optional L0 close crossed the setup barrier\n"; return 1;
            }
            setup.Release();
            const auto deadline2 = std::chrono::steady_clock::now() + std::chrono::seconds(60);
            bool drained = false;
            while (std::chrono::steady_clock::now() < deadline2) {
                if (!CheckScan(db, model, EncodeKey(rng() % key_space), 100, "funding-close")) return 1;
                const auto t = db.RunsPerTier();
                if (!t.empty() && t[0] == 0 && db.IdleL0Closes() > closes_before) { drained = true; break; }
            }
            std::cout << "idle l0 closes=" << db.IdleL0Closes() << " l0 runs now="
                      << db.RunsPerTier()[0] << '\n';
            if (!drained) { std::cerr << "L0 generation was not closed and promoted while idle\n"; return 1; }
            if (!CheckMany(db, model, rng, key_space, "after-l0-close")) return 1;
        }
        db.Shutdown();
    }
    {
        axiom::Database db(c);
        if (!CheckMany(db, model, rng, key_space, "reopened")) return 1;
        db.Shutdown();
    }
    std::cout << "idle fold passed\n";
    return 0;
}
