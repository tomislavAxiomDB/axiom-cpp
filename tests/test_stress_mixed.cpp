// Timed, many-caller correctness fixture. Each caller owns a disjoint key range
// in the same database, so its independent model remains exact while other
// callers exercise the shared WAL, memtables, routing and compaction machinery.
// Conflicting transactions are checked separately by test_model_concurrent.
#include "support/model_fixture.h"
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>

namespace {
using Steady = std::chrono::steady_clock;
std::string Prefix(uint32_t value) {
    std::string out(4, '\0');
    for (unsigned i = 0; i < 4; ++i) out[i] = char(value >> (24 - 8 * i));
    return out;
}
struct Worker {
    std::vector<std::string> keys;
    std::string lower, upper, failure;
    Model model;
    std::array<Harness::Saved, 2> snapshots;
    std::array<uint64_t, 12> coverage{};
    std::vector<uint64_t> last_seen;
    std::atomic<uint64_t> completed{0};
    uint64_t seed = 0, last_kind = 0;
};
void CheckView(Harness& h, Worker& worker, const axiom::ReadOptions& options, const Model& expected) {
    auto read = options; read.iterate_lower_bound = worker.lower; read.iterate_upper_bound = worker.upper;
    for (size_t family = 0; family < 3; ++family) {
        const auto& handle = h.Family(family); const auto& values = View(expected, handle.id());
        for (const auto& key : worker.keys) {
            std::vector<uint8_t> actual; const auto status = h.db->Get(read, handle, key, &actual);
            Expect(status, actual, values, key);
        }
        auto cursor = h.db->NewIterator(read, handle); Walk(*cursor, values);
    }
}
void Execute(Harness& h, Worker& worker, size_t maximum_value, Steady::time_point deadline,
             std::atomic<bool>& stop, std::atomic<uint64_t>& written, std::condition_variable& wake) {
    try {
        std::mt19937_64 random(worker.seed);
        const auto value = [&] {
            std::string out(random() % (maximum_value + 1), '\0');
            for (char& byte : out) byte = char(random());
            return out;
        };
        while (!stop.load() && Steady::now() < deadline) {
            const auto step = worker.completed.load();
            const size_t kind = step < worker.coverage.size() ? step : random() % worker.coverage.size();
            worker.last_kind = kind;
            const size_t family = random() % 3, index = random() % worker.keys.size();
            const auto& handle = h.Family(family); const auto& key = worker.keys[index];
            auto& values = worker.model[handle.id()];
            axiom::WriteOptions write; write.sync = random() % 2;
            uint64_t bytes = 0;
            if (kind == 0) {
                auto bytes_value = value(); Ok(h.db->Put(write, handle, key, bytes_value));
                bytes = key.size() + bytes_value.size(); values[key] = std::move(bytes_value);
            } else if (kind == 1) {
                Ok(h.db->Delete(write, handle, key)); values.erase(key); bytes = key.size();
            } else if (kind == 2) {
                auto operand = value();
                if (values[key].size() + operand.size() > maximum_value) {
                    Ok(h.db->Put(write, handle, key, operand)); values[key] = operand;
                } else { Ok(h.db->Merge(write, handle, key, operand)); values[key] += operand; }
                bytes = key.size() + operand.size();
            } else if (kind == 3) {
                auto next = worker.model; axiom::WriteBatch batch;
                for (size_t f = 0; f < 3; ++f) {
                    const auto& target = h.Family(f); auto payload = value();
                    Ok(batch.Put(target, key, payload)); next[target.id()][key] = payload;
                    bytes += key.size() + payload.size();
                }
                Ok(h.db->Write(write, batch)); worker.model = std::move(next);
            } else if (kind == 4 || kind == 5) {
                axiom::TransactionOptions options;
                options.mode = kind == 4 ? axiom::TransactionOptions::Mode::kOptimistic : axiom::TransactionOptions::Mode::kPessimistic;
                options.serializable = random() % 2;
                std::unique_ptr<axiom::Transaction> tx; Ok(h.db->BeginTransaction(write, options, &tx));
                auto next = worker.model;
                for (size_t f = 0; f < 3; ++f) {
                    const auto& target = h.Family(f); auto payload = value();
                    Ok(tx->Put(target, key, payload)); next[target.id()][key] = payload;
                    bytes += key.size() + payload.size();
                }
                Ok(tx->SetSavePoint()); Ok(tx->Delete(handle, key)); Ok(tx->RollbackToSavePoint());
                std::vector<uint8_t> actual; const auto status = tx->Get(handle, key, &actual);
                Expect(status, actual, View(next, handle.id()), key);
                if (random() % 2) { Ok(tx->Commit()); worker.model = std::move(next); }
                else { Ok(tx->Rollback()); bytes = 0; }
            } else if (kind == 6) {
                const size_t last = index + 1 + random() % (worker.keys.size() - index);
                const auto end = last == worker.keys.size() ? worker.upper : worker.keys[last];
                Ok(h.db->DeleteRange(write, handle, key, end));
                values.erase(values.lower_bound(key), values.lower_bound(end)); bytes = key.size() + end.size();
            } else if (kind == 7) {
                auto& saved = worker.snapshots[random() % worker.snapshots.size()];
                saved.read.snapshot = h.db->GetSnapshot(); saved.model = worker.model;
            } else if (kind == 8) {
                const auto& saved = worker.snapshots[random() % worker.snapshots.size()];
                CheckView(h, worker, saved.read, saved.read.snapshot ? saved.model : worker.model);
            } else if (kind == 9) {
                auto read = axiom::ReadOptions{}; read.snapshot = h.db->GetSnapshot();
                read.iterate_lower_bound = worker.lower; read.iterate_upper_bound = worker.upper;
                auto cursor = h.db->NewIterator(read, handle); const auto before = values;
                auto payload = value(); Ok(h.db->Put(write, handle, key, payload));
                values[key] = payload; bytes = key.size() + payload.size(); Walk(*cursor, before);
            } else if (kind == 10) {
                std::vector<axiom::Slice> keys; std::vector<const axiom::ColumnFamilyHandle*> families;
                for (const auto& ask : worker.keys) { keys.emplace_back(ask); families.push_back(&handle); }
                std::vector<std::vector<uint8_t>> actual(keys.size()); std::vector<axiom::Status> statuses(keys.size());
                Ok(h.db->MultiGet({}, families.data(), keys.data(), keys.size(), actual.data(), statuses.data()));
                for (size_t i = 0; i < keys.size(); ++i) Expect(statuses[i], actual[i], values, worker.keys[i]);
            } else {
                CheckView(h, worker, {}, worker.model);
                worker.snapshots[random() % worker.snapshots.size()] = {};
                const size_t other = random() % worker.last_seen.size();
                std::vector<uint8_t> actual;
                const auto status = h.db->Get({}, h.Family(0), Prefix(other) + "version", &actual);
                if (!status.IsNotFound()) {
                    Ok(status); Require(actual.size() == 8, "invalid concurrent version stamp");
                    uint64_t observed = 0;
                    for (unsigned i = 0; i < 8; ++i) observed = (observed << 8) | actual[i];
                    Require(observed >= worker.last_seen[other], "latest point read moved backwards");
                    worker.last_seen[other] = observed;
                }
            }
            // One ordered writer per stamp; observers in other threads must
            // never see its latest-read value move backwards across compaction.
            std::string stamp(8, '\0');
            for (unsigned i = 0; i < 8; ++i) stamp[i] = char((step + 1) >> (56 - 8 * i));
            const auto stamp_key = worker.lower + "version";
            Ok(h.db->Put(write, h.Family(0), stamp_key, stamp));
            worker.model[h.Family(0).id()][stamp_key] = stamp;
            bytes += stamp_key.size() + stamp.size();
            if (bytes) { written.fetch_add(bytes); wake.notify_one(); }
            ++worker.coverage[kind]; worker.completed.fetch_add(1);
        }
        for (const auto& saved : worker.snapshots) if (saved.read.snapshot) CheckView(h, worker, saved.read, saved.model);
        worker.snapshots = {}; CheckView(h, worker, {}, worker.model);
    } catch (const std::exception& error) {
        worker.failure = error.what(); stop.store(true); wake.notify_all();
    }
}
}

int main(int argc, char** argv) {
    if (argc != 8) {
        std::cerr << "usage: test_stress_mixed FRESH_ROOT SEED SECONDS THREADS KEYS_PER_THREAD VALUE_BYTES directory|pool\n"; return 2;
    }
    const std::filesystem::path root(argv[1]);
    bool created = false;
    try {
        const auto number = [](const char* text) {
            size_t used = 0; const auto value = std::stoull(text, &used);
            Require(text[0] != '-' && used == std::string(text).size(), "invalid unsigned argument"); return value;
        };
        const auto seed = number(argv[2]), seconds = number(argv[3]), threads = number(argv[4]);
        const auto keys_per_thread = number(argv[5]), value_bytes = number(argv[6]);
        const std::string backend(argv[7]);
        Require(seconds && seconds <= uint64_t(INT64_MAX / 1000000000) && threads >= 2 && threads < UINT32_MAX &&
                keys_per_thread >= 4 && keys_per_thread < UINT32_MAX && value_bytes && value_bytes < SIZE_MAX &&
                (backend == "directory" || backend == "pool"), "invalid stress dimensions");
        Require(!std::filesystem::exists(root), "output root must be fresh"); std::filesystem::create_directories(root); created = true;
        std::vector<std::unique_ptr<Worker>> workers; std::vector<std::string> domain;
        for (uint32_t t = 0; t < threads; ++t) {
            auto worker = std::make_unique<Worker>(); worker->lower = Prefix(t); worker->upper = Prefix(t + 1); worker->seed = seed + t;
            worker->last_seen.resize(threads);
            for (uint32_t k = 0; k < keys_per_thread; ++k) {
                worker->keys.push_back(worker->lower + Prefix(k)); domain.push_back(worker->keys.back());
            }
            workers.push_back(std::move(worker));
        }
        Harness h(root, true, backend == "pool", 2, std::move(domain));
        std::atomic<bool> stop{false}; std::atomic<uint64_t> written{0}, maintenance_count{0};
        std::mutex mutex; std::condition_variable wake; std::string maintenance_failure;
        const auto began = Steady::now(), deadline = began + std::chrono::seconds(seconds);
        std::vector<std::thread> callers;
        std::thread maintenance([&] {
            try {
                uint64_t previous = 0;
                for (;;) {
                    std::unique_lock<std::mutex> lock(mutex);
                    wake.wait_until(lock, deadline, [&] { return stop.load() || written.load() - previous >= h.options.memory_budget_bytes; });
                    if (stop.load() || Steady::now() >= deadline) break;
                    previous = written.load(); lock.unlock(); Ok(h.db->Flush()); Ok(h.db->CompactRange()); ++maintenance_count;
                }
            } catch (const std::exception& error) { maintenance_failure = error.what(); stop.store(true); wake.notify_all(); }
        });
        struct Join {
            std::atomic<bool>& stop; std::condition_variable& wake;
            std::vector<std::thread>& callers; std::thread& maintenance;
            ~Join() {
                stop.store(true); wake.notify_all();
                for (auto& caller : callers) if (caller.joinable()) caller.join();
                if (maintenance.joinable()) maintenance.join();
            }
        } join{stop, wake, callers, maintenance};
        for (auto& worker : workers) callers.emplace_back([&, actor = worker.get()] {
            Execute(h, *actor, value_bytes, deadline, stop, written, wake);
        });
        while (!stop.load() && Steady::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::seconds(1));
            uint64_t complete = 0; for (const auto& worker : workers) complete += worker->completed.load();
            Save(root / "progress.json", {{"state", "RUNNING"}, {"operations", complete}, {"threads", threads},
                {"elapsed_seconds", std::chrono::duration<double>(Steady::now() - began).count()}, {"maintenance_cycles", maintenance_count.load()}});
        }
        stop.store(true); wake.notify_all();
        for (auto& caller : callers) caller.join();
        maintenance.join();
        Json result{{"seed", seed}, {"seconds", seconds}, {"threads", threads}, {"backend", backend},
                    {"maintenance_cycles", maintenance_count.load()}, {"workers", Json::array()}};
        bool failed = !maintenance_failure.empty();
        for (const auto& worker : workers) {
            worker->snapshots = {};
            failed = failed || !worker->failure.empty();
            for (auto count : worker->coverage) failed = failed || count == 0;
            result["workers"].push_back({{"seed", worker->seed}, {"completed", worker->completed.load()},
                {"last_kind", worker->last_kind}, {"coverage", worker->coverage}, {"error", worker->failure}});
            for (const auto& [family, values] : worker->model) h.model[family].insert(values.begin(), values.end());
        }
        result["maintenance_error"] = maintenance_failure;
        result["state"] = failed ? "FAILED" : "VERIFYING"; Save(root / "result.json", result);
        Require(!failed, "mixed workload failure; see per-worker result.json");
        Ok(h.db->Flush()); h.Reopen(); h.families = {}; Ok(h.db->Close()); h.db.reset(); h.mount.reset();
        result["state"] = "PASS"; result["elapsed_seconds"] = std::chrono::duration<double>(Steady::now() - began).count();
        Save(root / "result.json", result); std::cout << "STRESS PASS " << result.dump() << '\n'; return 0;
    } catch (const std::exception& error) {
        if (created) Save(root / "failure.json", {{"state", "FAILED"}, {"error", error.what()}});
        std::cerr << "STRESS FAILED " << error.what() << '\n'; return 1;
    }
}
