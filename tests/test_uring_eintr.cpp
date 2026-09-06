// Range scans must survive signals landing on threads blocked in io_uring
// waits (ptrace attach, SIGSTOP/SIGCONT, profilers, any handler without
// SA_RESTART). io_uring_enter(GETEVENTS) returns -EINTR in that case and the
// kernel does NOT restart it.
//
// WHY THIS TEST EXISTS (2026-09-06). A 1B Workload E run logged 1.16M
// "[scan] read failure on leased run" lines, on every live bucket and at
// arbitrary valid pages, starting the second a debugger attached to the
// process. UringRead::PreadBatch treated the -EINTR from io_uring_wait_cqe as
// fatal and returned with completions still queued; every later batch on that
// thread then harvested one stale completion and left one of its own behind,
// so one request per scan failed forever and slabs received the wrong bytes
// (4,332 "entry-page-header" failures = garbage page content). The thread was
// poisoned permanently and the run's results were invalid.
//
// The test drives scans from several threads against a model while the main
// thread storms them with SIGUSR1 (handler installed WITHOUT SA_RESTART).
// Every scan must succeed and match the model, before and after the storm.
#include "database.h"

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <map>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include <pthread.h>
#include <unistd.h>

namespace {

using Key = std::vector<uint8_t>;
using Model = std::map<Key, std::vector<uint8_t>>;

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

void OnSignal(int) {}

struct Outcome {
    std::atomic<uint64_t> scans{0};
    std::atomic<uint64_t> failures{0};    // Scan returned false
    std::atomic<uint64_t> mismatches{0};  // Scan returned wrong records
};

void ScanWorker(axiom::Database& db, const Model& model, uint64_t key_space,
                uint64_t seed, std::atomic<bool>& stop, Outcome& out) {
    std::mt19937_64 rng(seed);
    std::vector<axiom::Database::ScanRecord> got;
    while (!stop.load(std::memory_order_relaxed)) {
        const uint64_t k = rng() % (key_space + 16);
        const size_t limit = 1 + rng() % 100;
        const Key start = EncodeKey(k);
        got.clear();
        std::error_code ec;
        out.scans.fetch_add(1, std::memory_order_relaxed);
        if (!db.Scan(start.data(), start.size(), limit, got, ec)) {
            out.failures.fetch_add(1, std::memory_order_relaxed);
            continue;
        }
        auto it = model.lower_bound(start);
        size_t i = 0;
        bool ok = true;
        for (; it != model.end() && i < limit; ++it, ++i) {
            if (i >= got.size() || got[i].key != it->first || got[i].value != it->second) {
                ok = false;
                break;
            }
        }
        if (ok && i != got.size()) ok = false;
        if (!ok) out.mismatches.fetch_add(1, std::memory_order_relaxed);
    }
}

}  // namespace

int main() {
    ::setenv("AXIOM_WAL_DIRECT", "0", 1);
    ::setenv("AXIOM_WAL_SFR", "0", 1);
    ::setenv("AXIOM_TRLMAP_LAZY_SEGS", "1", 1);
    const std::filesystem::path dir =
        std::filesystem::temp_directory_path() /
        ("axiom-uring-eintr-" + std::to_string(::getpid()));
    struct Cleanup {
        std::filesystem::path path;
        ~Cleanup() { std::error_code e; std::filesystem::remove_all(path, e); }
    } cleanup{dir};
    std::error_code rm;
    std::filesystem::remove_all(dir, rm);

    // A handler without SA_RESTART: io_uring_enter returns -EINTR to user
    // space, exactly what a ptrace attach or SIGSTOP/SIGCONT produces.
    struct sigaction sa {};
    sa.sa_handler = OnSignal;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    if (sigaction(SIGUSR1, &sa, nullptr) != 0) { perror("sigaction"); return 1; }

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

    const uint64_t key_space = 120000;
    const size_t value_len = 120;
    std::mt19937_64 rng(0xe1a7);
    Model model;
    axiom::Database db(c);
    uint64_t written = 0;
    for (int chunk = 0; chunk < 40; ++chunk) {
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
    }
    {
        const auto tiers = db.RunsPerTier();
        size_t total = 0;
        std::cout << "written=" << written << " runs_per_tier=";
        for (size_t t = 0; t < tiers.size(); ++t) { std::cout << (t ? "," : "") << tiers[t]; total += tiers[t]; }
        std::cout << " total=" << total << '\n';
        if (total < 2) { std::cerr << "need >= 2 runs for a multi-request wave\n"; return 1; }
    }

    const size_t kThreads = 8;
    std::atomic<bool> stop{false};
    Outcome out;
    std::vector<std::thread> workers;
    for (size_t i = 0; i < kThreads; ++i)
        workers.emplace_back(ScanWorker, std::ref(db), std::cref(model), key_space,
                             0x5eed + i, std::ref(stop), std::ref(out));

    // Phase 1: quiet baseline.
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    const uint64_t quiet_scans = out.scans.load();
    const uint64_t quiet_fail = out.failures.load() + out.mismatches.load();

    // Phase 2: signal storm. Each worker is interrupted ~every 200 us for 3 s,
    // so a large share of io_uring waits return -EINTR.
    const auto storm_end = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    uint64_t signals = 0;
    while (std::chrono::steady_clock::now() < storm_end) {
        for (auto& w : workers) {
            pthread_kill(w.native_handle(), SIGUSR1);
            ++signals;
        }
        std::this_thread::sleep_for(std::chrono::microseconds(200));
    }
    const uint64_t storm_scans = out.scans.load() - quiet_scans;
    const uint64_t storm_fail = out.failures.load() + out.mismatches.load() - quiet_fail;

    // Phase 3: after the storm every thread must still be healthy: a poisoned
    // ring fails one request per wave forever.
    std::this_thread::sleep_for(std::chrono::seconds(2));
    stop.store(true);
    for (auto& w : workers) w.join();
    const uint64_t after_scans = out.scans.load() - quiet_scans - storm_scans;
    const uint64_t after_fail = out.failures.load() + out.mismatches.load() - quiet_fail - storm_fail;

    std::cout << "quiet: scans=" << quiet_scans << " bad=" << quiet_fail
              << "\nstorm: signals=" << signals << " scans=" << storm_scans << " bad=" << storm_fail
              << "\nafter: scans=" << after_scans << " bad=" << after_fail
              << "\nscan read failures counted by db=" << db.GetScanStats().errors << '\n';
    db.Shutdown();
    if (quiet_fail != 0 || storm_fail != 0 || after_fail != 0) {
        std::cerr << "scans failed or returned wrong records under EINTR\n";
        return 1;
    }
    if (storm_scans == 0 || after_scans == 0) {
        std::cerr << "workers made no progress\n";
        return 1;
    }
    std::cout << "uring eintr passed\n";
    return 0;
}
