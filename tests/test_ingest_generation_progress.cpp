#include "axiom/db.h"
#include "axiom/sst_file_writer.h"
#include "database.h"

#include <atomic>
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
    static Database& Native(DB& db) { return *db.NativeForTesting(); }
};
struct FlushOwnershipTestPeer {
    static uint64_t Generation(Database& db) {
        return db.next_l0_set_ordinal_.load(std::memory_order_relaxed) / db.config_.k_l0;
    }
    static uint32_t Levels(Database& db) { return db.config_.l0_max_generations; }
    static uint32_t Slots(Database& db) { return db.config_.k_l0; }
};
}
namespace {
namespace fs = std::filesystem;
using namespace axiom;
using namespace std::chrono_literals;
void Require(bool ok, const char* why) { if (!ok) throw std::runtime_error(why); }
void Ok(const Status& status) { if (!status.ok()) throw std::runtime_error(status.ToString()); }
std::string Key(uint64_t number) {
    std::string result(9, '\0'); result[0] = 'z';
    for (unsigned i = 0; i != 8; ++i) result[i + 1] = char(number >> (56 - i * 8));
    return result;
}
Options Fixture(bool wal) {
    // Existing ingest correctness geometry. Representative settings are untouched.
    Options o; o.disable_wal = !wal; o.memory_budget_bytes = 8u << 20;
    o.memtable_bytes = 256u << 10; o.memtable_shards = 2; o.adaptive_memtable_shards = false;
    o.flush_threads = o.compaction_threads = 2; o.k_l0 = o.k_general = 2; o.routing_bits = 12;
    return o;
}
struct Gate {
    std::promise<void> entered, release;
    std::shared_future<void> released = release.get_future().share();
    std::atomic<bool> done{false};
    void Release() { if (!done.exchange(true)) release.set_value(); }
};
struct ReleaseGate { std::shared_ptr<Gate> gate; ~ReleaseGate() { gate->Release(); } };
void Point(DB& db, const std::string& key, const std::string& wanted, const ReadOptions& read = {}) {
    std::vector<uint8_t> value; Ok(db.Get(read, key, &value));
    Require(std::string(value.begin(), value.end()) == wanted, "point history changed");
}
void Model(DB& db, uint64_t records, bool committed) {
    auto it = db.NewIterator(); it->SeekToFirst();
    Require(it->Valid() && it->key().ToString() == "m" &&
            it->value().ToString() == (committed ? "imported" : "old"), "import model mismatch");
    it->Next();
    const std::string wanted(64, 'w');
    for (uint64_t i = 0; i != records; ++i) {
        Require(it->Valid() && it->key().ToString() == Key(i) && it->value().ToString() == wanted,
                "independent generation lost or reordered records");
        it->Next();
    }
    Require(!it->Valid(), "extra record after generation reuse"); Ok(it->status());
    for (uint64_t i = 0; i < records; i += 127) Point(db, Key(i), wanted);
}
void Check(const fs::path& root, bool wal, bool rollback) {
    fs::create_directories(root);
    bool emitted = false;
    Ok(SstFileWriter::Write({}, (root / "source").string(), [&](auto* row, bool* end) {
        if (emitted) { *end = true; return Status{}; }
        emitted = true; row->key = "m"; row->value = "imported"; return Status{};
    }));
    const auto options = Fixture(wal);
    std::unique_ptr<DB> db; Ok(DB::Open(options, (root / "db").string(), &db));
    Ok(db->Put({}, "m", "old"));
    ReadOptions old; old.snapshot = db->GetSnapshot();
    auto gate = std::make_shared<Gate>();
    IngestTestPeer::Hook(*db, [gate, rollback](const char* phase) {
        if (std::string_view(phase) != "before_commit") return;
        gate->entered.set_value(); gate->released.wait();
        if (rollback) throw std::runtime_error("injected held-generation rollback");
    });
    std::future<void> writes;
    auto ingest = std::async(std::launch::async, [&] {
        return db->IngestExternalFile((root / "source").string());
    });
    ReleaseGate release{gate}; // Release the import before either future is destroyed.
    Require(gate->entered.get_future().wait_for(30s) == std::future_status::ready,
            "import did not reach its publication hold");
    auto& native = IngestTestPeer::Native(*db);
    const uint64_t initial = FlushOwnershipTestPeer::Generation(native);
    const uint64_t cycles = 3 * FlushOwnershipTestPeer::Levels(native);
    const uint64_t rounds = cycles * FlushOwnershipTestPeer::Slots(native);
    constexpr uint64_t batch_records = 128;
    writes = std::async(std::launch::async, [&] {
        const std::string value(64, 'w');
        for (uint64_t round = 0; round != rounds; ++round) {
            WriteBatch batch;
            for (uint64_t i = round * batch_records; i != (round + 1) * batch_records; ++i)
                Ok(batch.Put(Key(i), value));
            Ok(db->Write({}, batch)); Ok(db->Flush());
        }
    });
    const bool progressed = writes.wait_for(30s) == std::future_status::ready;
    if (!progressed) gate->Release();
    writes.get(); Require(progressed, "independent flushes waited for held import at generation wrap");
    Require(FlushOwnershipTestPeer::Generation(native) >= initial + cycles,
            "progress test did not cross the configured physical generation count");
    Point(*db, "m", "old"); Point(*db, "m", "old", old);
    Point(*db, Key(rounds * batch_records - 1), std::string(64, 'w'));
    // A snapshot still respects the unfinished sequence prefix. Its completion
    // is intentionally NOT required while the import owns that prefix.
    gate->Release(); const auto status = ingest.get(); IngestTestPeer::Hook(*db, {});
    if (rollback) Require(status.IsCorruption(), "held import did not roll back"); else Ok(status);
    Model(*db, rounds * batch_records, !rollback); Point(*db, "m", "old", old);
    old = {}; Ok(db->Close()); db.reset();
    Ok(DB::Open(options, (root / "db").string(), &db));
    Model(*db, rounds * batch_records, !rollback); Ok(db->Close());
}
}
int main() {
    char pattern[] = "/tmp/axiom-ingest-generation-XXXXXX";
    const char* made = mkdtemp(pattern); if (!made) return 1;
    const fs::path root(made);
    try {
        Check(root / "commit-nowal", false, false);
        Check(root / "rollback-nowal", false, true);
        Check(root / "commit-wal", true, false);
        Check(root / "rollback-wal", true, true);
        fs::remove_all(root);
        std::cout << "PASS independent generation reuse during held import, rollback, WAL and reopen\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << " evidence=" << root << '\n'; return 1;
    }
}
