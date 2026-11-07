#include "axiom/db.h"
#include "axiom/sst_file_writer.h"

#include <atomic>
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <future>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <unistd.h>

namespace axiom {
struct IngestTestPeer {
    static void Hook(DB& db, std::function<void(const char*)> hook) {
        db.SetIngestTestHook(std::move(hook));
    }
};
}
namespace {
using namespace std::chrono_literals;
namespace fs = std::filesystem;
constexpr uint64_t kRecords = (uint64_t{1} << 20) + 17;
constexpr uint64_t kOutside = 65536;
void Require(bool ok, const char* why) { if (!ok) throw std::runtime_error(why); }
void Ok(const axiom::Status& status) { if (!status.ok()) throw std::runtime_error(status.ToString()); }
std::string Key(char prefix, uint64_t number) {
    std::string key(9, '\0'); key[0] = prefix;
    for (unsigned i = 0; i != 8; ++i) key[i + 1] = char(number >> (56 - i * 8));
    return key;
}
axiom::Options Fixture() {
    // The existing ingest correctness profile, never a representative run.
    axiom::Options o; o.disable_wal = true; o.memory_budget_bytes = 8u << 20;
    o.memtable_shards = 2; o.adaptive_memtable_shards = false; o.memtable_bytes = 256u << 10;
    o.flush_threads = 2; o.compaction_threads = 2; o.k_l0 = 2; o.k_general = 2; o.routing_bits = 12;
    return o;
}
struct Gate {
    std::promise<void> entered, release;
    std::shared_future<void> released = release.get_future().share();
    std::atomic<bool> done{false};
    void Release() { if (!done.exchange(true)) release.set_value(); }
};
struct ReleaseGate {
    std::shared_ptr<Gate> gate;
    ~ReleaseGate() { gate->Release(); }
};
void Get(axiom::DB& db, const std::string& key, const std::string& wanted,
         const axiom::ReadOptions& options = {}) {
    std::vector<uint8_t> value; Ok(db.Get(options, key, &value));
    Require(std::string(value.begin(), value.end()) == wanted, "import value or snapshot changed");
}
void Model(axiom::DB& db, bool later) {
    auto it = db.NewIterator(); it->SeekToFirst();
    for (uint64_t i = 0; i != kRecords; ++i) {
        Require(it->Valid() && it->key().ToString() == Key('k', i) &&
                it->value().ToString() == (later && i == 0 ? "later" : "imported"),
                "grouped import key/value mismatch");
        it->Next();
    }
    const std::string value(64, 'x');
    for (uint64_t i = 0; i != kOutside; ++i) {
        Require(it->Valid() && it->key().ToString() == Key('z', i) && it->value().ToString() == value,
                "independent write was lost");
        it->Next();
    }
    Require(!it->Valid(), "extra grouped import record"); Ok(it->status());
}
void Check(const fs::path& root) {
    const auto source = root / "source", path = root / "db";
    uint64_t next = 0; std::string key;
    Ok(axiom::SstFileWriter::Write({}, source.string(), [&](auto* record, bool* end) {
        if (next == kRecords) { *end = true; return axiom::Status{}; }
        key = Key('k', next++); record->key = key; record->value = "imported";
        return axiom::Status{};
    }));
    auto options = Fixture(); std::unique_ptr<axiom::DB> db;
    Ok(axiom::DB::Open(options, path.string(), &db)); Ok(db->Put({}, Key('k', 0), "old"));
    axiom::ReadOptions old; old.snapshot = db->GetSnapshot();
    auto gate = std::make_shared<Gate>();
    axiom::IngestTestPeer::Hook(*db, [gate](const char* phase) {
        if (std::string_view(phase) != "before_route_partition") return;
        gate->entered.set_value(); gate->released.wait();
    });
    std::future<void> writes;
    auto import = std::async(std::launch::async, [&] { return db->IngestExternalFile(source.string()); });
    ReleaseGate release{gate};
    Require(gate->entered.get_future().wait_for(30s) == std::future_status::ready,
            "large import did not reach hash preparation");
    writes = std::async(std::launch::async, [&] {
        const std::string value(64, 'x');
        for (uint64_t i = 0; i != kOutside;) {
            axiom::WriteBatch batch;
            for (const uint64_t end = std::min(kOutside, i + 128); i != end; ++i)
                Ok(batch.Put(Key('z', i), value));
            Ok(db->Write({}, batch));
        }
        Ok(db->Flush());
        axiom::ReadOptions captured; captured.snapshot = db->GetSnapshot();
        Get(*db, Key('k', 0), "old", captured);
    });
    const bool progressed = writes.wait_for(30s) == std::future_status::ready;
    if (!progressed) gate->Release();
    writes.get(); Require(progressed, "hash preparation held generation/sequence capacity");
    Get(*db, Key('k', 0), "old"); Get(*db, Key('k', 0), "old", old);
    gate->Release(); Ok(import.get()); axiom::IngestTestPeer::Hook(*db, {});
    Model(*db, false); Get(*db, Key('k', 0), "old", old); old = {};
    Ok(db->Put({}, Key('k', 0), "later"));
    axiom::IngestTestPeer::Hook(*db, [](const char* phase) {
        if (std::string_view(phase) == "before_durability")
            throw std::runtime_error("injected grouped routing rollback");
    });
    Require(db->IngestExternalFile(source.string()).IsCorruption(), "grouped precommit failure was lost");
    axiom::IngestTestPeer::Hook(*db, {}); Model(*db, true);
    for (const auto& entry : fs::directory_iterator(path))
        Require(entry.path().filename().string().rfind(".ingest-", 0) != 0,
                "grouped import left private scratch");
    Ok(db->Close()); db.reset();
    Ok(axiom::DB::Open(options, path.string(), &db)); Model(*db, true); Ok(db->Close());
}
}
int main() {
    const auto root = fs::temp_directory_path() / ("axiom-grouped-import-" + std::to_string(getpid()));
    try {
        fs::create_directory(root); Check(root); fs::remove_all(root);
        std::cout << "PASS grouped import preparation progress, full models, rollback and reopen\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n'; fs::remove_all(root); return 1;
    }
}
