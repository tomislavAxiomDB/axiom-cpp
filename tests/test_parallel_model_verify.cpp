#include "../bench/range_move_live.h"

#include <filesystem>
#include <future>
#include <iostream>
#include <unistd.h>

namespace {
using namespace std::chrono_literals;
using namespace range_move_live;
void Require(bool ok, const char* text) { if (!ok) throw std::runtime_error(text); }
struct Gate {
    std::promise<void> release;
    std::shared_future<void> released = release.get_future().share();
    bool done = false;
    void Open() { if (!done) { done = true; release.set_value(); } }
    ~Gate() { Open(); }
};
struct OpenOnExit { Gate& gate; ~OpenOnExit() { gate.Open(); } };
axiom::Options Fixture() {
    axiom::Options o;
    o.disable_wal = true; o.memory_budget_bytes = 8u << 20;
    o.memtable_bytes = 256u << 10; o.memtable_shards = 2; o.adaptive_memtable_shards = false;
    o.flush_threads = o.compaction_threads = 2; o.k_l0 = o.k_general = 2; o.routing_bits = 12;
    return o;
}
void Load(axiom::DB& db, const VerificationModel& model) {
    axiom::WriteBatch batch;
    std::string value;
    for (uint64_t i = 0; i < model.Size(); ++i)
        Ok(batch.Put(model.KeyAt(i), model.ValueAt(i, value)));
    Ok(db.Write({}, batch));
}
void Rejected(axiom::DB& db, const VerificationModel& model) {
    bool rejected = false;
    try { (void)axiom_bench::VerifyModel(db, model, 4); }
    catch (const std::runtime_error&) { rejected = true; }
    Require(rejected, "incorrect model was accepted");
}
void Run(const std::string& root) {
    Arguments args; args.keys = args.writer_window = 101; args.value_bytes = 100;
    VerificationModel model(args, 236); // Wrap the writer window twice.
    auto options = Fixture(); std::unique_ptr<axiom::DB> db;
    Ok(axiom::DB::Open(options, root, &db));
    Arguments empty_args = args; empty_args.keys = 0;
    VerificationModel empty(empty_args, 0);
    auto result = axiom_bench::VerifyModel(*db, empty, 4);
    Require(result.records == 0 && result.workers == 1, "empty model coverage changed");
    Ok(db->Put({}, "unexpected", "v")); Rejected(*db, empty); Ok(db->Delete({}, "unexpected"));
    Arguments one_args = args; one_args.keys = one_args.writer_window = 1;
    VerificationModel one(one_args, 0); Load(*db, one);
    result = axiom_bench::VerifyModel(*db, one, 4);
    Require(result.records == 1 && result.workers == 1, "singleton worker bound changed");
    Ok(db->Delete({}, one.KeyAt(0)));
    Load(*db, model); Ok(db->Flush());
    for (size_t workers : {size_t{1}, size_t{2}, size_t{4}}) {
        result = axiom_bench::VerifyModel(*db, model, workers);
        Require(result.records == model.Size() && result.workers == std::min<uint64_t>(workers, model.Size()),
                "uneven partition coverage changed");
    }
    bool rejected_zero = false;
    try { (void)axiom_bench::VerifyModel(*db, model, 0); }
    catch (const std::invalid_argument&) { rejected_zero = true; }
    Require(rejected_zero, "zero verification workers accepted");
    // Holding the first partition cannot prevent another from finishing.
    {
        Gate gate; std::promise<void> first, other;
        auto entered = first.get_future(), completed = other.get_future();
        axiom_bench::VerificationHooks hooks;
        hooks.before_range = [&](size_t i) { if (i == 0) { first.set_value(); gate.released.wait(); } };
        hooks.after_range = [&](size_t i) { if (i == 1) other.set_value(); };
        auto task = std::async(std::launch::async, [&] { return axiom_bench::VerifyModel(*db, model, 2, {}, &hooks); });
        OpenOnExit release{gate};
        Require(entered.wait_for(10s) == std::future_status::ready, "first range never reached execution");
        Require(completed.wait_for(10s) == std::future_status::ready, "independent range serialized behind held range");
        Require(task.wait_for(0ms) == std::future_status::timeout, "verifier returned while a worker was held");
        gate.Open(); Require(task.get().records == model.Size(), "parallel model count changed");
    }
    // Snapshot is captured before worker launch. Writes between launch and
    // reading must not change any partition's view, including extra keys.
    {
        Gate gate; std::promise<void> ready; std::atomic<unsigned> arrived{0};
        auto all_ready = ready.get_future();
        axiom_bench::VerificationHooks hooks;
        hooks.before_range = [&](size_t) {
            if (arrived.fetch_add(1) + 1 == 4) ready.set_value();
            gate.released.wait();
        };
        auto task = std::async(std::launch::async, [&] { return axiom_bench::VerifyModel(*db, model, 4, {}, &hooks); });
        OpenOnExit release{gate};
        Require(all_ready.wait_for(10s) == std::future_status::ready, "verification workers did not start");
        Ok(db->Put({}, model.KeyAt(0), "new-value"));
        Ok(db->Delete({}, model.KeyAt(100))); Ok(db->Put({}, "outside-model", "new-key"));
        gate.Open(); Require(task.get().records == model.Size(), "partitions did not share one snapshot");
        Rejected(*db, model); Load(*db, model); Ok(db->Delete({}, "outside-model"));
    }
    // Lower/upper extremes, gaps, and keys immediately adjacent to a split
    // must be checked, not skipped by seeking only expected key prefixes.
    const std::vector<std::string> extras{"", "a", Key('k', 49) + "!", Key('k', 50) + "!",
        Key('k', 101), "m", Key('x', 0) + "!", Key('x', 101), "z"};
    for (const auto& key : extras) {
        Ok(db->Put({}, key, "extra")); Rejected(*db, model); Ok(db->Delete({}, key));
    }
    for (uint64_t ordinal : {uint64_t{0}, uint64_t{50}, uint64_t{101}, uint64_t{201}}) {
        const auto key = model.KeyAt(ordinal);
        Ok(db->Delete({}, key)); Rejected(*db, model);
        Ok(db->Put({}, key, "wrong")); Rejected(*db, model);
        std::string scratch; Ok(db->Put({}, key, model.ValueAt(ordinal, scratch)));
    }
    // An error in one worker must not let the caller destroy shared state
    // while another worker is still executing.
    {
        Gate gate; std::promise<void> entered, failed_range;
        auto held = entered.get_future(), reached = failed_range.get_future();
        axiom_bench::VerificationHooks hooks;
        hooks.before_range = [&](size_t i) {
            if (i == 0) { entered.set_value(); gate.released.wait(); }
            else { held.wait(); failed_range.set_value(); throw std::runtime_error("injected worker failure"); }
        };
        auto task = std::async(std::launch::async, [&] { return axiom_bench::VerifyModel(*db, model, 2, {}, &hooks); });
        OpenOnExit release{gate};
        Require(reached.wait_for(10s) == std::future_status::ready, "failing worker did not execute");
        Require(task.wait_for(100ms) == std::future_status::timeout, "failed verifier abandoned a live worker");
        gate.Open(); bool failed = false;
        try { (void)task.get(); } catch (const std::runtime_error&) { failed = true; }
        Require(failed, "worker failure was swallowed");
    }
    Require(axiom_bench::VerifyModel(*db, model, 4).records == model.Size(), "failure left verification unusable");
    Ok(db->Flush()); Ok(db->Close()); db.reset();
    options.create_if_missing = false; Ok(axiom::DB::Open(options, root, &db));
    Require(axiom_bench::VerifyModel(*db, model, 4).records == model.Size(), "reopened model differs");
    Ok(db->Close());
}
}
int main() {
    const auto root = std::filesystem::temp_directory_path() / ("axiom-parallel-verify-" + std::to_string(getpid()));
    try {
        Run(root.string()); std::filesystem::remove_all(root);
        std::cout << "parallel model verification passed\n"; return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n'; std::filesystem::remove_all(root); return 1;
    }
}
