#include "database.h"
#include "axiom/db.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>
#include <unistd.h>

namespace axiom {
struct MemtableSlotStorageTestPeer {
    static size_t Mask(const Memtable& table) { return table.slot_mask_; }
    static Memtable::SlotId Load(const Memtable& table, size_t slot) {
        return table.slots_[slot].load(std::memory_order_acquire);
    }
    static bool Eligible(const Memtable& table, uint64_t hash) { return table.NfMaybePresent(hash); }
};
struct DatabaseSnapshotTestPeer {
    static bool NoMemoryReaders(Database& db) {
        std::shared_lock<std::shared_mutex> active(db.active_set_mutex_);
        std::lock_guard<std::mutex> queue(db.flush_queue_mutex_);
        const auto* set = db.active_memtable_set_.load();
        if (set && set->HasReaders()) return false;
        for (const auto& entry : db.flush_queue_) if (entry.first->HasReaders()) return false;
        for (const auto* set : db.flushing_sets_) if (set->HasReaders()) return false;
        return true;
    }
    // Synthetic duplicate replicas at one completed sequence exercise the
    // existing strict-greater winner precedence. No publication occurs during
    // the tested snapshot; the active arena is pinned for these private puts.
    static void EqualSequenceRows(Database& db, Slice key, uint64_t sequence) {
        std::shared_lock<std::shared_mutex> active(db.active_set_mutex_);
        auto* set = db.active_memtable_set_.load(std::memory_order_acquire);
        if (!set || set->GetMemtables().size() != 2) throw std::runtime_error("tie fixture needs two active shards");
        set->AddReader();
        struct Release { MemtableSet* set; ~Release() { set->ReleaseReader(); } } release{set};
        for (size_t i = 0; i < 2; ++i) {
            auto* table = set->GetMemtables()[i];
            if (sequence < table->SequenceBase()) throw std::runtime_error("tie fixture invalid sequence base");
            const std::string value = i ? "later-shard" : "first-shard";
            if (table->Put(reinterpret_cast<const uint8_t*>(key.data()), key.size(),
                reinterpret_cast<const uint8_t*>(value.data()), value.size(), sequence - table->SequenceBase(),
                RecordType::kPut) != Memtable::PutResult::kInserted)
                throw std::runtime_error("tie fixture admission failed");
        }
    }
    static size_t PointShards(Database& db, Slice key) {
        std::shared_lock<std::shared_mutex> active(db.active_set_mutex_);
        const auto* set = db.active_memtable_set_.load();
        const MemSpan probe{reinterpret_cast<const uint8_t*>(key.data()), static_cast<uint32_t>(key.size())};
        const auto hash = MemSpanHash{}(probe);
        size_t result = 0;
        for (const auto* table : set->GetMemtables()) result += table->LatestSequence(probe, hash) != UINT64_MAX;
        return result;
    }
};
}
namespace {
using Table = axiom::Memtable;
using Peer = axiom::MemtableSlotStorageTestPeer;
using Record = axiom::MemtableSlot;
void Require(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
void Ok(const axiom::Status& status) { if (!status.ok()) throw std::runtime_error(status.ToString()); }
std::string Text(const std::vector<uint8_t>& value) { return {value.begin(), value.end()}; }
axiom::MemSpan Span(const std::string& key) {
    return {reinterpret_cast<const uint8_t*>(key.data()), static_cast<uint32_t>(key.size())};
}
uint64_t Hash(const std::string& key) { return axiom::MemSpanHash{}(Span(key)); }
std::string Encoded(uint64_t sequence) {
    std::string value(16, '\0');
    for (size_t i = 0; i < 8; ++i) {
        value[i] = static_cast<char>(sequence >> (56 - 8 * i));
        value[i + 8] = static_cast<char>((~sequence) >> (56 - 8 * i));
    }
    return value;
}
void Put(Table& table, const std::string& key, uint64_t sequence,
         axiom::RecordType type = axiom::RecordType::kPut, bool empty_value = false) {
    const auto value = type == axiom::RecordType::kDelete || empty_value ? std::string{} : Encoded(sequence);
    Require(table.Put(Span(key).data, key.size(), reinterpret_cast<const uint8_t*>(value.data()),
                      value.size(), sequence, type) == Table::PutResult::kInserted,
            "fixture table admission failed");
}
void ScalarParity(Table& table, const std::vector<std::string>& owned) {
    Require(owned.size() <= Table::kLatestProbeBatch, "fixture exceeded staged lane cap");
    std::array<axiom::MemSpan, 64> keys{}; std::array<uint64_t, 64> hashes{};
    std::array<const Record*, 65> output{};
    for (size_t i = 0; i < owned.size(); ++i) { keys[i] = Span(owned[i]); hashes[i] = Hash(owned[i]); }
    const auto* sentinel = table.PublishedRecordCount() ? table.RecordAtIndex(0) : nullptr;
    output[owned.size()] = sentinel;
    Require(table.FindLatestBatch(keys.data(), hashes.data(), owned.size(), output.data()),
            "valid latest batch refused");
    Require(output[owned.size()] == sentinel, "batch touched beyond its exact output extent");
    for (size_t i = 0; i < owned.size(); ++i) {
        std::vector<uint8_t> value; uint64_t sequence = 0;
        axiom::RecordType type = axiom::RecordType::kPut;
        const bool found = table.GetWithSeq(keys[i].data, keys[i].len, value, sequence, &type);
        const auto* actual = output[i];
        Require(found == (actual != nullptr), "staged latest presence differs from scalar");
        if (!actual) continue;
        Require(sequence == table.Sequence(*actual) && type == actual->type() &&
                actual->key_len() == keys[i].len && (keys[i].len == 0 ||
                std::memcmp(actual->key, keys[i].data, keys[i].len) == 0) &&
                actual->value_len() == value.size() && (value.empty() ||
                std::memcmp(actual->value, value.data(), value.size()) == 0),
                "staged latest sequence/type/value differs from scalar");
    }
}
void InvalidAndBinary() {
    Table table(1u << 20, 256, 1u << 20);
    std::array<const Record*, 65> output{};
    Require(table.FindLatestBatch(nullptr, nullptr, 0, nullptr), "zero batch is not a no-op");
    Put(table, "anchor", 1); output.fill(table.RecordAtIndex(0)); const auto saved = output;
    const std::string empty; const auto key = Span(empty);
    const uint64_t hash = axiom::MemSpanHash{}(key);
    Require(!table.FindLatestBatch(&key, &hash, 65, output.data()) && output == saved,
            "overcap batch mutated output");
    Require(!table.FindLatestBatch(nullptr, &hash, 1, output.data()) && output == saved &&
            !table.FindLatestBatch(&key, nullptr, 1, output.data()) && output == saved &&
            !table.FindLatestBatch(&key, &hash, 1, nullptr), "invalid pointers were accepted or touched");
    const std::vector<std::string> owned{"", std::string("\0", 1), std::string("\0\0", 2),
        std::string("a\0b", 3), std::string("\xff\0", 2), "missing", "anchor"};
    for (size_t i = 0; i + 2 < owned.size(); ++i)
        Put(table, owned[i], 10 + i, i == 2 ? axiom::RecordType::kDelete :
            (i == 3 ? axiom::RecordType::kMerge : axiom::RecordType::kPut), i == 0);
    ScalarParity(table, {}); ScalarParity(table, {owned.front()}); ScalarParity(table, owned);
    Put(table, owned[3], 99); Put(table, owned[3], 42, axiom::RecordType::kDelete);
    ScalarParity(table, owned);
    std::vector<std::string> duplicate(64, owned[3]); ScalarParity(table, duplicate);
    std::string nf_absent;
    for (size_t i = 0; i < 10000; ++i) {
        auto candidate = "nf-absent/" + std::to_string(i);
        if (!Peer::Eligible(table, Hash(candidate))) { nf_absent = std::move(candidate); break; }
    }
    Require(!nf_absent.empty(), "negative-filter fixture did not find an actual absent bit");
    const auto skipped = Table::NfSkipped(); ScalarParity(table, {nf_absent});
    Require(Table::NfSkipped() > skipped, "actual negative filter did not reject absence");
}
void StagedMechanism() {
    Table table(512u << 10, 4096, 512u << 10);
    std::vector<std::string> owned; std::vector<bool> used(Peer::Mask(table) + 1, false);
    for (size_t i = 0; owned.size() < 64 && i < (Peer::Mask(table) + 1) * 256; ++i) {
        auto key = "distinct-home/" + std::to_string(i); const size_t home = Hash(key) & Peer::Mask(table);
        if (!used[home]) { used[home] = true; owned.push_back(std::move(key)); }
    }
    Require(owned.size() == 64, "fixture could not find64 distinct initial slots");
    std::array<axiom::MemSpan, 64> keys{}; std::array<uint64_t, 64> hashes{};
    std::array<const Record*, 64> output{};
    std::vector<size_t> loads(Peer::Mask(table) + 1, 0);
    for (size_t i = 0; i < owned.size(); ++i) {
        Put(table, owned[i], i + 1); keys[i] = Span(owned[i]); hashes[i] = Hash(owned[i]);
    }
    size_t initial_loads = 0, rechecks = 0, lookups = 0;
    size_t prefetch_slots = 0, prefetch_ids = 0, prefetch_records = 0, prefetch_keys = 0;
    Require(Table::ProbeLatestBatch(keys.data(), hashes.data(), 64, Peer::Mask(table), nullptr,
        output.data(), [&](size_t slot) {
            if (loads[slot]++ == 0) ++initial_loads;
            else {
                Require(prefetch_keys == 64 && lookups == 64,
                        "matching-slot recheck occurred before other demanded key loads were exposed");
                ++rechecks;
            }
            return Peer::Load(table, slot);
        }, [&](Table::SlotId id) {
            Require(initial_loads == 64 && prefetch_ids == 64,
                    "record lookup serialized before all independent slot loads");
            ++lookups; return table.RecordAtIndex(id - 1);
        }, [&](size_t) { ++prefetch_slots; }, [&](Table::SlotId) { ++prefetch_ids; },
        [&](const Record*) { ++prefetch_records; }, [&](const uint8_t*) {
            Require(lookups == 64, "key prefetch serialized before all record lookups"); ++prefetch_keys;
        }), "actual staged template refused valid inputs");
    Require(initial_loads == 64 && rechecks == 64 && lookups == 64 && prefetch_slots >= 64 &&
            prefetch_ids == 64 && prefetch_records == 64 && prefetch_keys == 64,
            "fixture did not exercise all actual staged callbacks");
    for (size_t i = 0; i < 64; ++i) Require(output[i] && output[i]->sequence() == i + 1,
            "staged phases changed lane ordering");
    ScalarParity(table, owned);
    std::cout << "batched-memory-probe lanes=64 initial-slot-loads=" << initial_loads
              << " record-lookups=" << lookups << " matching-rechecks=" << rechecks
              << " prefetch-callbacks=" << prefetch_slots + prefetch_ids + prefetch_records + prefetch_keys << '\n';
}
void CollisionsAndReplacement() {
    Table table(512u << 10, 4096, 512u << 10);
    std::vector<std::string> owned;
    for (size_t i = 0; owned.size() < 65 && i < (Peer::Mask(table) + 1) * 256; ++i) {
        auto key = "same-home/" + std::to_string(i);
        if ((Hash(key) & Peer::Mask(table)) == 0) owned.push_back(std::move(key));
    }
    Require(owned.size() == 65, "fixture failed to discover real linear-probe collisions");
    for (size_t i = 0; i < 64; ++i) Put(table, owned[i], i + 1);
    std::vector<std::string> query(owned.begin(), owned.begin() + 63); query.push_back(owned[64]);
    ScalarParity(table, query);
    Put(table, owned[7], 100, axiom::RecordType::kDelete);
    Put(table, owned[31], 101, axiom::RecordType::kMerge); ScalarParity(table, query);
    Table one(512u << 10, 4096, 512u << 10); const std::string key = "replace-on-recheck";
    Put(one, key, 1); const auto probe = Span(key); const auto hash = Hash(key);
    const Record* result = nullptr; size_t loads = 0, lookups = 0;
    Require(Table::ProbeLatestBatch(&probe, &hash, 1, Peer::Mask(one), nullptr, &result,
        [&](size_t slot) {
            if (++loads == 2) Put(one, key, 2, axiom::RecordType::kMerge);
            return Peer::Load(one, slot);
        }, [&](Table::SlotId id) { ++lookups; return one.RecordAtIndex(id - 1); },
        [](size_t) {}, [](Table::SlotId) {}, [](const Record*) {}, [](const uint8_t*) {}),
        "replacement probe refused");
    Require(loads >= 4 && lookups == 2 && result && result->sequence() == 2 &&
            result->type() == axiom::RecordType::kMerge && result->value_len() == 16 &&
            std::memcmp(result->value, Encoded(2).data(), 16) == 0,
            "slot replacement did not retry immutable sequence/value selection");
    ScalarParity(one, {key});
}
void ConcurrentRecords() {
    Table table(8u << 20, 128, 8u << 20);
    std::array<std::string, 4> owned{{"concurrent/a", "concurrent/b", "concurrent/c", "concurrent/d"}};
    for (const auto& key : owned) Put(table, key, 1);
    std::array<axiom::MemSpan, 64> keys{}; std::array<uint64_t, 64> hashes{};
    std::array<const Record*, 64> output{};
    for (size_t i = 0; i < 64; ++i) { keys[i] = Span(owned[i % 4]); hashes[i] = Hash(owned[i % 4]); }
    std::atomic<bool> start{false}, stop{false}, done{false}; std::exception_ptr failure;
    std::thread writer([&] {
        try {
            while (!start.load(std::memory_order_acquire)) std::this_thread::yield();
            for (uint64_t i = 2; i < 10002 && !stop.load(); ++i) {
                Put(table, owned[i % 4], i); if (i % 32 == 0) std::this_thread::yield();
            }
        } catch (...) { failure = std::current_exception(); }
        done.store(true, std::memory_order_release);
    });
    try {
        start.store(true, std::memory_order_release);
        for (size_t iteration = 0; iteration < 1000 || !done.load(std::memory_order_acquire); ++iteration) {
            Require(table.FindLatestBatch(keys.data(), hashes.data(), 64, output.data()), "concurrent probe refused");
            for (const auto* record : output) {
                Require(record && record->type() == axiom::RecordType::kPut && record->value_len() == 16,
                        "concurrent record presence/type/length torn");
                const auto expected = Encoded(table.Sequence(*record));
                std::array<uint8_t, 16> copied{}; std::memcpy(copied.data(), record->value, copied.size());
                Require(std::memcmp(copied.data(), expected.data(), copied.size()) == 0,
                        "concurrent batch paired sequence with another record's value");
            }
        }
    } catch (...) { stop.store(true); writer.join(); throw; }
    writer.join(); if (failure) std::rethrow_exception(failure);
}
axiom::DatabaseConfig Config(const std::string& path) {
    // Isolated correctness geometry; representative benchmark settings unchanged.
    axiom::DatabaseConfig c; c.data_directory = path; c.disable_wal = true;
    c.size_tiered = true; c.rolling_bottom = true; c.num_memtables = 2;
    c.adaptive_memtable_shards = false; c.max_memtable_size = 256u << 10;
    c.memtable_pipeline_budget_bytes = 8u << 20; c.memtable_expected_entry_bytes = 64;
    c.num_flush_threads = 2; c.num_flush_sort_threads = 2; c.num_compaction_threads = 2;
    c.merge_partitions = 4; c.chunk_num_pages = 1; c.k_l0 = 2; c.k_general = 2;
    c.l0_max_generations = 4; c.trlmap_bit_space_power = 12; c.trlmap_lookahead_bits = 8;
    c.delayed_write_bytes_per_sec = 0; c.malloc_trim_interval_ms = 0; return c;
}
void WinnerSnapshotAndHandoff(const std::string& path) {
    axiom::Database db(Config(path));
    std::vector<std::string> owned; std::map<std::string, std::string> model;
    for (size_t i = 0; i < 135; ++i) {
        owned.push_back("row/" + std::to_string(10000 + i)); model[owned.back()] = "old/" + std::to_string(i);
    }
    const std::string binary("binary\0key", 10);
    owned.insert(owned.end(), {"", binary, owned.front(), "absent"}); model[""] = ""; model[binary] = "binary";
    for (const auto& [key, value] : model) Ok(db.Put({}, key, value));
    axiom::ReadOptions old{db.GetSnapshot()};
    std::exception_ptr writer_error;
    std::thread writer([&] {
        try { Ok(db.Put({}, owned[0], "new")); Ok(db.Delete({}, owned[1])); Ok(db.Put({}, owned[2], "newer")); }
        catch (...) { writer_error = std::current_exception(); }
    });
    writer.join(); if (writer_error) std::rethrow_exception(writer_error);
    Require(axiom::DatabaseSnapshotTestPeer::PointShards(db, owned[0]) == 2,
            "fixture failed to create actual competing writer shards");
    std::vector<axiom::Slice> keys; for (const auto& key : owned) keys.emplace_back(key);
    std::vector<std::vector<uint8_t>> values(keys.size()); std::vector<axiom::Status> statuses(keys.size());
    const auto check_old = [&] {
        for (size_t i = 0; i < owned.size(); ++i) {
            const auto expected = model.find(owned[i]);
            Require(expected == model.end() ? statuses[i].IsNotFound() && values[i].empty() :
                statuses[i].ok() && Text(values[i]) == expected->second, "snapshot batch changed value/input order");
        }
    };
    Ok(db.MultiGet(old, keys.data(), keys.size(), values.data(), statuses.data())); check_old();
    Ok(db.MultiGet({}, keys.data(), keys.size(), values.data(), statuses.data()));
    Require(statuses[0].ok() && Text(values[0]) == "new" && statuses[1].IsNotFound() &&
            values[1].empty() && statuses[2].ok() && Text(values[2]) == "newer",
            "greatest-sequence memory winner changed");
    struct Context { axiom::Database* db; const std::vector<std::string>* keys; size_t finishes = 0; } context{&db, &owned};
    const axiom::Database::MultiGetSource source{&context,
        +[](void* raw, size_t begin, size_t count, axiom::Slice* output) {
            const auto& c = *static_cast<Context*>(raw);
            for (size_t i = 0; i < count; ++i) output[i] = (*c.keys)[begin + i];
        }, +[](void* raw, size_t, size_t) {
            auto& c = *static_cast<Context*>(raw);
            Require(axiom::DatabaseSnapshotTestPeer::NoMemoryReaders(*c.db), "borrowed memory survived finish");
            if (c.finishes++ == 0) c.db->ForceFlush();
        }};
    Ok(db.MultiGet(old, keys.size(), values.data(), statuses.data(), source));
    Require(context.finishes == 3, "64-lane window callback count changed"); check_old();
    for (size_t i = 0; i < keys.size(); ++i) {
        std::vector<uint8_t> scalar; const auto status = db.Get(old, keys[i], &scalar);
        Require(status.code() == statuses[i].code() && scalar == values[i], "postflush batch differs from scalar snapshot");
    }
    Require(axiom::DatabaseSnapshotTestPeer::NoMemoryReaders(db), "batch leaked SetGuard readers");
    old.snapshot = {}; db.Shutdown();
}
void EqualSequencePrecedence(const std::string& path) {
    axiom::Database db(Config(path)); Ok(db.Put({}, "anchor", "value"));
    uint64_t sequence;
    { const auto completed = db.GetSnapshot(); sequence = completed.read_before() - 1; }
    axiom::DatabaseSnapshotTestPeer::EqualSequenceRows(db, "same-sequence", sequence);
    const std::array<axiom::Slice, 3> keys{{"same-sequence", "same-sequence", "absent"}};
    std::array<std::vector<uint8_t>, 3> values; std::array<axiom::Status, 3> statuses;
    Ok(db.MultiGet({}, keys.data(), keys.size(), values.data(), statuses.data()));
    Require(statuses[0].ok() && statuses[1].ok() && Text(values[0]) == "first-shard" &&
            values[0] == values[1] && statuses[2].IsNotFound() && values[2].empty(),
            "equal-sequence batch no longer keeps original first-shard precedence");
    Require(axiom::DatabaseSnapshotTestPeer::NoMemoryReaders(db), "tie batch leaked memory owners");
    db.Shutdown();
}
class Append final : public axiom::MergeOperator {
public:
    const char* Name() const override { return "batched-memory-probe.append.v1"; }
    axiom::Status PartialMerge(axiom::Slice, axiom::Slice older, axiom::Slice newer,
                              std::vector<uint8_t>* output) const override {
        output->clear();
        if (!older.empty()) output->insert(output->end(), older.data(), older.data() + older.size());
        if (!newer.empty()) output->insert(output->end(), newer.data(), newer.data() + newer.size());
        return {};
    }
    axiom::Status FullMerge(axiom::Slice key, const axiom::Slice* base, axiom::Slice operand,
                           std::vector<uint8_t>* output) const override {
        return PartialMerge(key, base ? *base : axiom::Slice{}, operand, output);
    }
};
void RangeMergeReopen(const std::string& path) {
    axiom::Options options; options.disable_wal = true; options.memory_budget_bytes = 8u << 20;
    options.memtable_shards = 2; options.adaptive_memtable_shards = false; options.memtable_bytes = 256u << 10;
    options.flush_threads = 2; options.compaction_threads = 2; options.k_l0 = 2; options.k_general = 2; options.routing_bits = 12;
    options.merge_operators["default"] = std::make_shared<Append>();
    std::unique_ptr<axiom::DB> db; Ok(axiom::DB::Open(options, path, &db));
    for (const auto& key : {"a", "b", "c", "merge", "deleted"}) Ok(db->Put({}, key, "base"));
    Ok(db->Flush()); axiom::ReadOptions old{db->GetSnapshot()};
    Ok(db->DeleteRange({}, "a", "d")); Ok(db->Put({}, "b", "after-range"));
    Ok(db->Merge({}, "merge", "-operand")); Ok(db->Delete({}, "deleted"));
    const std::vector<std::string> owned{"merge", "a", "b", "c", "deleted", "merge", "absent"};
    const auto check = [&](const axiom::ReadOptions& read, bool historical) {
        std::vector<axiom::Slice> keys; for (const auto& key : owned) keys.emplace_back(key);
        std::vector<std::vector<uint8_t>> values(keys.size()); std::vector<axiom::Status> statuses(keys.size());
        Ok(db->MultiGet(read, keys.data(), keys.size(), values.data(), statuses.data()));
        for (size_t i = 0; i < keys.size(); ++i) {
            std::vector<uint8_t> scalar; const auto status = db->Get(read, keys[i], &scalar);
            Require(status.code() == statuses[i].code() && scalar == values[i], "range/merge scalar parity changed");
            const bool present = owned[i] != "absent" && (historical || owned[i] == "b" || owned[i] == "merge");
            Require(present ? statuses[i].ok() : statuses[i].IsNotFound(), "range/delete presence changed");
            if (present) Require(Text(values[i]) == (historical ? "base" : owned[i] == "b" ? "after-range" : "base-operand"),
                                 "range/merge bytes changed");
        }
    };
    check(old, true); check({}, false); Ok(db->Flush()); check(old, true); check({}, false);
    old.snapshot = {}; Ok(db->Close()); Ok(axiom::DB::Open(options, path, &db)); check({}, false); Ok(db->Close());
}
} // namespace
int main() {
    struct TerminalPools {
        ~TerminalPools() {
            axiom::MemtablePool::Instance().SetCapCount(0);
            axiom::SlabPool::Instance().SetRetentionCap(0);
        }
    } terminal;
    const auto path = (std::filesystem::temp_directory_path() /
        ("axiom-batched-memory-probe-" + std::to_string(::getpid()))).string();
    try {
        Require(::setenv("AXIOM_MT_NEGFILTER", "1", 1) == 0 && ::setenv("AXIOM_MT_KEYSHARD", "0", 1) == 0,
                "fixture-only environment setup failed");
        InvalidAndBinary(); StagedMechanism(); CollisionsAndReplacement(); ConcurrentRecords();
        WinnerSnapshotAndHandoff(path + "-batch"); EqualSequencePrecedence(path + "-tie");
        RangeMergeReopen(path + "-merge");
        std::filesystem::remove_all(path + "-batch"); std::filesystem::remove_all(path + "-tie");
        std::filesystem::remove_all(path + "-merge");
        std::cout << "batched-memory-probe: PASS\n"; return 0;
    } catch (const std::exception& error) {
        std::cerr << "batched-memory-probe: FAIL: " << error.what() << '\n'; return 1;
    }
}
