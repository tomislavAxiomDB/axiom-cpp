// Small, seeded combinations of already-supported transaction operations.
// No engine hooks/settings change. Each round has an independent finite model
// of legal atomic publications, including every permitted intermediate snapshot.
#include "support/model_fixture.h"
#include <atomic>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <numeric>
#include <thread>

namespace {
using Changes = std::vector<Json>;
void ApplyAll(Harness& h, Model& model, const Changes& changes) {
    for (const auto& change : changes) Apply(model[h.Family(change.at("family")).id()], change);
}
void Buffer(Harness& h, axiom::Transaction& tx, const Changes& changes) {
    for (const auto& change : changes) {
        const auto& family = h.Family(change.at("family"));
        const auto key = Unhex(change.at("key"));
        const auto kind = change.at("kind").get<std::string>();
        if (kind == "put") Ok(tx.Put(family, key, Unhex(change.at("value"))));
        else if (kind == "merge") Ok(tx.Merge(family, key, Unhex(change.at("value"))));
        else if (kind == "delete") Ok(tx.Delete(family, key));
        else throw std::runtime_error("invalid transaction change");
    }
}
axiom::WriteBatch Batch(Harness& h, const Changes& changes) {
    axiom::WriteBatch batch;
    for (const auto& change : changes) {
        const auto& family = h.Family(change.at("family"));
        const auto key = Unhex(change.at("key"));
        const auto kind = change.at("kind").get<std::string>();
        if (kind == "put") Ok(batch.Put(family, key, Unhex(change.at("value"))));
        else if (kind == "range") Ok(batch.DeleteRange(family, key, Unhex(change.at("end"))));
        else throw std::runtime_error("invalid ordinary batch change");
    }
    return batch;
}
Model ReadSnapshot(Harness& h) {
    axiom::ReadOptions read; read.snapshot = h.db->GetSnapshot();
    Model actual;
    for (size_t i = 0; i <= h.families.size(); ++i) {
        auto& values = actual[h.Family(i).id()];
        auto cursor = h.db->NewIterator(read, h.Family(i));
        for (cursor->SeekToFirst(); cursor->Valid(); cursor->Next()) {
            Require(values.emplace(cursor->key().ToString(), cursor->value().ToString()).second,
                    "duplicate key in snapshot");
        }
        Ok(cursor->status());
        // Point reads and both iterator directions must agree at this cut.
        for (const auto& key : h.keys) {
            std::vector<uint8_t> value;
            Expect(h.db->Get(read, h.Family(i), key, &value), value, values, key);
        }
        Walk(*cursor, values);
    }
    return actual;
}
class Start {
    std::mutex mutex_;
    std::condition_variable condition_;
    bool released_ = false;
public:
    void Wait() { std::unique_lock<std::mutex> lock(mutex_); condition_.wait(lock, [&] { return released_; }); }
    void Release() { std::lock_guard<std::mutex> lock(mutex_); released_ = true; condition_.notify_all(); }
};
Json MakeRound(std::mt19937_64& random, const std::vector<std::string>& keys,
               size_t index, size_t maximum_value) {
    std::vector<size_t> selected(keys.size()); std::iota(selected.begin(), selected.end(), 0);
    std::shuffle(selected.begin(), selected.end(), random);
    const size_t mode = index % 4;
    const auto value = [&] {
        // Include values spanning pages, empty values and embedded zero bytes.
        const size_t length = random() % (maximum_value + 1);
        std::string result(length, '\0');
        for (auto& byte : result) byte = static_cast<char>(random());
        return Hex(result);
    };
    const auto changes = [&](const std::string& key, unsigned actor) {
        return Changes{
            {{"family", 0}, {"key", Hex(key)}, {"kind", "put"},
             {"value", Hex(std::to_string(index) + ":" + std::to_string(actor))}},
            {{"family", 1}, {"key", Hex(key)}, {"kind", "merge"}, {"value", value()}},
            {{"family", 2}, {"key", Hex(key)}, {"kind", random() % 2 ? "put" : "delete"}, {"value", value()}}};
    };
    const auto& guard = keys[selected[0]];
    const auto& a_key = mode == 2 ? keys[selected[1]] : guard;
    const auto& b_key = mode == 0 || mode == 2 ? guard : keys[selected[1]];
    Changes ordinary;
    const auto& ordinary_key = keys[selected[2]];
    for (size_t family = 0; family < 3; ++family) {
        const bool range = (index + family) % 2;
        ordinary.push_back({{"family", family}, {"key", Hex(ordinary_key)},
            {"kind", range ? "range" : "put"}, {"end", Hex(ordinary_key + '\0')}, {"value", value()}});
    }
    return {{"mode", mode}, {"a", changes(a_key, 0)}, {"b", changes(b_key, 1)},
        {"ordinary", ordinary}, {"guard", Hex(guard)}, {"discarded", Hex(keys[selected[3]])},
        {"a_pessimistic", mode == 3 || (mode == 1 && bool(random() % 2))},
        {"sync", bool(random() % 2)}};
}

Json Round(Harness& h, const Json& program, std::ofstream& events) {
    const auto mode = program.at("mode").get<size_t>();
    Require(mode < 4, "invalid round mode");
    const auto a_changes = program.at("a").get<Changes>();
    const auto b_changes = program.at("b").get<Changes>();
    const auto ordinary = program.at("ordinary").get<Changes>();
    const Model before = h.model;
    h.snapshots[0].read.snapshot = h.db->GetSnapshot(); h.snapshots[0].model = before;
    axiom::WriteOptions writes; writes.sync = program.at("sync");
    std::array<std::unique_ptr<axiom::Transaction>, 2> tx;
    for (size_t actor = 0; actor < tx.size(); ++actor) {
        axiom::TransactionOptions options;
        options.serializable = actor == 0 && mode == 2;
        if (actor == 0 && program.at("a_pessimistic").get<bool>())
            options.mode = axiom::TransactionOptions::Mode::kPessimistic;
        Ok(h.db->BeginTransaction(writes, options, &tx[actor]));
    }
    const auto guard = Unhex(program.at("guard"));
    if (mode == 3) {
        std::vector<uint8_t> value;
        Expect(tx[1]->GetForUpdate(guard, &value), value, View(before, h.Family(0).id()), guard);
    }
    std::array<Model, 2> overlays{before, before};
    std::array<std::vector<std::unique_ptr<axiom::Iterator>>, 2> pinned;
    for (size_t actor = 0; actor < tx.size(); ++actor) {
        const auto& changes = actor == 0 ? a_changes : b_changes;
        Buffer(h, *tx[actor], changes); ApplyAll(h, overlays[actor], changes);
        Ok(tx[actor]->SetSavePoint());
        const auto discarded = Unhex(program.at("discarded"));
        for (size_t family = 0; family < 3; ++family)
            Ok(tx[actor]->Put(h.Family(family), discarded, "rolled-back-private-write"));
        if (mode == 2 && actor == 0) {
            std::vector<uint8_t> value;
            Expect(tx[actor]->Get(guard, &value), value, View(before, h.Family(0).id()), guard);
        }
        Ok(tx[actor]->RollbackToSavePoint());
        for (size_t family = 0; family < 3; ++family) {
            pinned[actor].push_back(tx[actor]->NewIterator({}, h.Family(family)));
            Walk(*pinned[actor].back(), View(overlays[actor], h.Family(family).id()));
        }
    }
    // Enumerate publications allowed by the program, independently of results.
    // An atomic snapshot must equal one entire state, never a cross-CF mixture.
    std::vector<Model> allowed;
    for (unsigned mask = 0; mask < 8; ++mask) {
        if ((mode == 0 && (mask & 3) == 3) || (mode == 2 && (mask & 1)) ||
            (mode == 3 && (mask & 2))) continue;
        auto model = before;
        if (mask & 1) ApplyAll(h, model, a_changes);
        if (mask & 2) ApplyAll(h, model, b_changes);
        if (mask & 4) ApplyAll(h, model, ordinary);
        allowed.push_back(std::move(model));
    }
    auto batch = Batch(h, ordinary);
    Start start;
    std::mutex log_mutex, completion_mutex;
    std::condition_variable completion_condition;
    std::array<bool, 2> completed{};
    std::array<axiom::Status, 2> outcomes;
    std::array<std::exception_ptr, 5> errors{};
    std::atomic<unsigned> running{4};
    std::atomic<bool> cancelled{false};
    size_t observations = 0;
    const auto log = [&](size_t actor, const char* event) {
        std::lock_guard<std::mutex> lock(log_mutex);
        Json record = {{"actor", actor}, {"event", event},
            {"ns", std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count()}};
        if (actor < 2 && std::string(event) == "end") record["status"] = outcomes[actor].ToString();
        events << record.dump() << '\n';
        events.flush();
    };
    const auto wait_actor = [&](size_t actor) {
        std::unique_lock<std::mutex> lock(completion_mutex);
        completion_condition.wait(lock, [&] { return completed[actor]; });
    };
    std::vector<std::thread> workers;
    const auto work = [&](size_t actor) {
        start.Wait();
        if (cancelled.load()) return;
        try {
            log(actor, "begin");
            if (actor < 2) {
                if (mode == 2 && actor == 0) wait_actor(1);
                if (mode == 3 && actor == 1) wait_actor(0);
                outcomes[actor] = tx[actor]->Commit();
            } else if (actor == 2) Ok(h.db->Write(writes, batch));
            else if (actor == 3) { Ok(h.db->Flush()); Ok(h.db->CompactRange()); }
            else {
                do {
                    const auto actual = ReadSnapshot(h);
                    Require(std::find(allowed.begin(), allowed.end(), actual) != allowed.end(),
                            "concurrent snapshot is not a legal atomic publication");
                    ++observations;
                    std::this_thread::yield();
                } while (running.load() != 0);
            }
            log(actor, "end");
        } catch (...) { errors[actor] = std::current_exception(); }
        if (actor < 2) {
            std::lock_guard<std::mutex> lock(completion_mutex);
            completed[actor] = true; completion_condition.notify_all();
        }
        if (actor < 4) --running;
    };
    try { for (size_t actor = 0; actor < errors.size(); ++actor) workers.emplace_back(work, actor); }
    catch (...) { cancelled = true; start.Release(); for (auto& worker : workers) worker.join(); throw; }
    start.Release();
    for (auto& worker : workers) worker.join();
    for (const auto& error : errors) if (error) std::rethrow_exception(error);
    for (const auto& outcome : outcomes)
        Require(outcome.ok() || outcome.IsBusy(), "unexpected commit result: " + outcome.ToString());
    if (mode == 0) Require(outcomes[0].ok() != outcomes[1].ok(), "same-snapshot competing writes need exactly one winner");
    if (mode == 1) Require(outcomes[0].ok() && outcomes[1].ok(), "independent transactions failed");
    if (mode == 2) Require(outcomes[0].IsBusy() && outcomes[1].ok(), "savepoint rollback discarded a read dependency");
    if (mode == 3) Require(outcomes[0].ok() && outcomes[1].IsBusy(), "pessimistic publication escaped optimistic validation");
    h.model = before;
    for (size_t actor = 0; actor < tx.size(); ++actor) {
        if (outcomes[actor].ok()) ApplyAll(h, h.model, actor == 0 ? a_changes : b_changes);
        else Ok(tx[actor]->Rollback());
        for (size_t family = 0; family < 3; ++family)
            Walk(*pinned[actor][family], View(overlays[actor], h.Family(family).id()));
    }
    ApplyAll(h, h.model, ordinary); h.CheckAll();
    Require(ReadSnapshot(h) == h.model, "final model differs");
    tx = {}; pinned = {}; h.snapshots.assign(h.snapshots.size(), {});
    uint64_t locks = 1;
    Require(h.db->GetIntProperty("axiom.transaction-locks", &locks) && locks == 0,
            "completed round retained transaction ownership");
    return {{"mode", mode}, {"a", outcomes[0].ToString()}, {"b", outcomes[1].ToString()},
            {"snapshot_observations", observations}};
}
} // namespace

int main(int argc, char** argv) {
    std::filesystem::path root;
    Json trace, results = Json::array();
    try {
        if (argc == 5 && std::string(argv[1]) == "--replay" && std::string(argv[3]) == "--root") {
            std::ifstream input(argv[2]); Require(bool(input), "cannot open trace"); input >> trace; root = argv[4];
        } else {
            Require(argc == 7, "usage: test_model_concurrent ROOT SEED ROUNDS KEYS VALUE_BYTES directory|pool");
            root = argv[1]; const auto seed = std::stoull(argv[2]), rounds = std::stoull(argv[3]);
            const auto keys = std::stoull(argv[4]), value_bytes = std::stoull(argv[5]);
            const std::string backend = argv[6];
            Require(rounds >= 4 && keys >= 4 && value_bytes > 0 &&
                (backend == "directory" || backend == "pool"), "invalid fixture dimensions");
            const auto domain = Generate(seed, 1, keys, 1, value_bytes, true, backend == "pool");
            trace = {{"schema", "axiom-concurrent-model-v1"}, {"seed", seed}, {"pool", backend == "pool"},
                {"keys", domain.at("keys")}, {"rounds", Json::array()}};
            std::vector<std::string> owned;
            for (const auto& key : trace.at("keys")) owned.push_back(Unhex(key));
            std::mt19937_64 random(seed);
            for (size_t round = 0; round < rounds; ++round)
                trace["rounds"].push_back(MakeRound(random, owned, round, value_bytes));
        }
        Require(trace.at("schema") == "axiom-concurrent-model-v1", "unknown trace schema");
        Require(!std::filesystem::exists(root), "output must be fresh");
        std::filesystem::create_directories(root); Save(root / "trace.json", trace);
        std::vector<std::string> keys;
        for (const auto& key : trace.at("keys")) keys.push_back(Unhex(key));
        Harness h(root, true, trace.at("pool"), 1, std::move(keys));
        for (size_t family = 0; family < 3; ++family) h.model[h.Family(family).id()] = {};
        std::ofstream events(root / "events.jsonl"); events.exceptions(std::ios::badbit | std::ios::failbit);
        for (const auto& round : trace.at("rounds")) {
            events << Json{{"round", results.size()}, {"event", "round-begin"}}.dump() << '\n'; events.flush();
            results.push_back(Round(h, round, events));
            std::cout << "CONCURRENT round=" << results.size() << " " << results.back().dump() << std::endl;
        }
        h.Reopen(); h.families = {}; Ok(h.db->Close()); h.db.reset(); h.mount.reset();
        Save(root / "result.json", {{"state", "PASS"}, {"rounds", results}, {"seed", trace.at("seed")},
            {"scope", "Bounded overlapping transaction/publication model, snapshots, maintenance and clean reopen; no performance or full arbitrary-history claim."}});
        return 0;
    } catch (const std::exception& error) {
        const Json failure = {{"state", "FAILED"}, {"error", error.what()}, {"completed_rounds", results}};
        if (!root.empty() && std::filesystem::exists(root / "trace.json")) Save(root / "failure.json", failure);
        std::cerr << failure.dump() << std::endl; return 1;
    }
}
