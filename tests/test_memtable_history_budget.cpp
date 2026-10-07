#include "memtable.h"

#include <algorithm>
#include <atomic>
#include <iostream>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>

namespace { std::atomic<int> fail_mapping{0}; }
extern "C" void* __real_mmap(void*, size_t, int, int, int, off_t);
extern "C" void* __wrap_mmap(void* address, size_t bytes, int protection,
                              int flags, int fd, off_t offset) {
    if (fail_mapping.load() != 0 && fail_mapping.fetch_sub(1) == 1) {
        errno = ENOMEM;
        return MAP_FAILED;
    }
    return __real_mmap(address, bytes, protection, flags, fd, offset);
}

namespace {
using Table = axiom::Memtable;
struct Value { std::string bytes; axiom::RecordType type; };
using Model = std::map<std::string, std::map<uint64_t, Value>>;
void Require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}
std::string Key(uint64_t sequence) {
    const unsigned id = sequence % 17;
    return id == 0 ? std::string{} : "key" + std::to_string(id);
}
Table::PutResult Insert(Table& table, Model& model, uint64_t sequence) {
    const auto key = Key(sequence);
    const auto type = sequence % 5 == 0 ? axiom::RecordType::kDelete : axiom::RecordType::kPut;
    const std::string value = type == axiom::RecordType::kDelete || sequence % 3 == 0 ?
        std::string{} : "value" + std::to_string(sequence);
    const auto result = table.Put(reinterpret_cast<const uint8_t*>(key.data()), key.size(),
        reinterpret_cast<const uint8_t*>(value.data()), value.size(), sequence, type);
    if (result == Table::PutResult::kInserted) model[key][sequence] = {value, type};
    return result;
}
void Check(const Table& table, const Model& model, const std::vector<uint64_t>& boundaries) {
    const auto records = table.SnapshotSortedWithHistory(axiom::VersionRetention(boundaries));
    Require(records.capacity() * sizeof(axiom::MemtableRecord) <=
                table.GetMemoryUsage().flush_snapshot_reservation,
            "history sort exceeded its existing memtable allowance");
    size_t position = 0;
    for (const auto& [key, versions] : model) {
        const axiom::MemSpan probe{reinterpret_cast<const uint8_t*>(key.data()),
                                   static_cast<uint32_t>(key.size())};
        Require(table.LatestSequence(probe, axiom::MemSpanHash{}(probe)) == versions.rbegin()->first,
                "sequence-only lookup lost an out-of-order write or deletion");
        std::set<uint64_t, std::greater<uint64_t>> expected{versions.rbegin()->first};
        for (uint64_t boundary : boundaries) {
            auto visible = versions.lower_bound(boundary);
            if (visible != versions.begin()) expected.insert(std::prev(visible)->first);
        }
        for (uint64_t sequence : expected) {
            Require(position < records.size(), "history omitted a needed version");
            const auto& record = records[position++];
            const auto found_key = record.key(), found_value = record.value();
            const auto& value = versions.at(sequence);
            Require(found_key.len == key.size() &&
                    (key.empty() || std::memcmp(found_key.data, key.data(), key.size()) == 0) &&
                    record.sequence_number() == sequence && record.type() == value.type &&
                    found_value.len == value.bytes.size() &&
                    (value.bytes.empty() || std::memcmp(found_value.data, value.bytes.data(), value.bytes.size()) == 0),
                    "history changed key/sequence/type/value or sort order");
        }
    }
    Require(position == records.size(), "history retained unneeded overwritten versions");
}
void BoundedHistory() {
    constexpr size_t budget = 512u << 10;
    Table table(budget, 128, budget);
    Model model;
    constexpr uint64_t first_bound = 2048;
    for (uint64_t sequence = 0; sequence < first_bound; ++sequence)
        Require(Insert(table, model, sequence) == Table::PutResult::kInserted, "initial history did not fit");
    const auto before = table.GetMemoryUsage();
    Require(before.flush_snapshot_reservation == 17 * sizeof(axiom::MemtableRecord),
            "no-snapshot overwrites acquired history capacity");
    const auto original = table.SnapshotSorted();
    std::atomic<bool> stop{false}, corrupted{false};
    std::thread reader([&] {
        while (!stop.load()) {
            for (const auto& record : original) {
                const auto key = record.key();
                const auto& expected = model.at(std::string(reinterpret_cast<const char*>(key.data), key.len)).rbegin()->second;
                if (record.type() != expected.type || record.sequence_number() >= first_bound)
                    corrupted.store(true);
            }
        }
    });
    table.ProtectSnapshotBoundary(first_bound);
    stop.store(true);
    reader.join();
    const auto protected_usage = table.GetMemoryUsage();
    Require(!corrupted.load() && protected_usage.BudgetedBytes() == before.BudgetedBytes() &&
            protected_usage.TotalAllocated() == before.TotalAllocated(),
            "history protection allocated storage or changed a concurrent record read");
    std::vector<uint64_t> bounds{0, first_bound};
    uint64_t next = first_bound;
    for (;;) {
        // Reserve four sequences, then install them out of order. Snapshot
        // boundaries themselves occur only after the entire reservation drains.
        bool full = false;
        for (uint64_t offset : {uint64_t{3}, uint64_t{0}, uint64_t{2}, uint64_t{1}}) {
            const auto result = Insert(table, model, next + offset);
            if (result != Table::PutResult::kInserted) {
                Require(result == Table::PutResult::kFull, "history admission returned an unexpected error");
                full = true;
                break;
            }
            Require(table.GetMemoryUsage().BudgetedBytes() <= budget,
                    "history admission exceeded the resident limit");
        }
        if (full) break;
        next += 4;
        if (next == first_bound + 512 || next == first_bound + 2048) {
            bounds.push_back(next);
            table.ProtectSnapshotBoundary(next);
        }
        Require(next < 100000, "history admission never reached its resident limit");
    }
    Require(next > first_bound + 2048, "fixture did not cover multiple live boundaries");
    const auto usage = table.GetMemoryUsage();
    Require(usage.flush_snapshot_reservation ==
                (17 + table.PublishedRecordCount() - first_bound) * sizeof(axiom::MemtableRecord),
            "sort reservation includes overwritten records before the first snapshot");
    Check(table, model, bounds);
    Check(table, model, {bounds.back()});
    Check(table, model, {});
    for (uint64_t boundary : bounds) {
        if (boundary == 0) continue;
        for (const auto& [key, versions] : model) {
            auto expected = versions.lower_bound(boundary);
            const bool present = expected != versions.begin();
            if (present) --expected;
            std::vector<uint8_t> value;
            uint64_t sequence = UINT64_MAX;
            axiom::RecordType type = axiom::RecordType::kPut;
            const bool found = table.GetAtSequence(reinterpret_cast<const uint8_t*>(key.data()),
                key.size(), boundary - 1, value, sequence, &type);
            Require(found == present && (!found || (sequence == expected->first &&
                    type == expected->second.type &&
                    value == std::vector<uint8_t>(expected->second.bytes.begin(), expected->second.bytes.end()))),
                    "bounded historical lookup lost a visible value or tombstone");
        }
    }
    Require(table.GetMemoryUsage().BudgetedBytes() == usage.BudgetedBytes() &&
            table.GetMemoryUsage().order_index == 0,
            "historical point lookup created an unfunded record index");
    bool refused = false;
    try { auto invalid = table.SnapshotSortedWithHistory(axiom::VersionRetention({100})); }
    catch (const std::logic_error&) { refused = true; }
    Require(refused, "unprotected old snapshot silently lost history");
    table.PrepareForPool();
    table.Reset(budget, 128, budget);
    Require(table.GetMemoryUsage().flush_snapshot_reservation == 0, "recycled table retained history charge");
    model.clear();
    Require(Insert(table, model, 100) == Table::PutResult::kInserted, "recycled table rejected a write");
    Check(table, model, {0, 100, 101});
}
void BoundariesAndVisibility() {
    Table table(512u << 10, 128, 512u << 10);
    Model model;
    table.ProtectSnapshotBoundary(0);
    for (uint64_t sequence = 0; sequence < 128; ++sequence)
        Require(Insert(table, model, sequence) == Table::PutResult::kInserted, "empty boundary fixture failed");
    Check(table, model, {0, 34, 68, 102, 128});
    bool refused = false;
    try { table.ProtectSnapshotBoundary(100); }
    catch (const std::logic_error&) { refused = true; }
    Require(refused, "snapshot boundary accepted an undrained writer");
    axiom::VersionRetention retention({10}, 20);
    axiom::VersionRetention::Cursor cursor(retention);
    for (unsigned key = 0; key < 2; ++key) {
        cursor.ResetKey();
        std::vector<uint64_t> kept;
        for (uint64_t version : {25, 22, 19, 15, 9, 8})
            if (cursor.Keep(version)) kept.push_back(version);
        Require(kept == std::vector<uint64_t>({25, 22, 19, 9}),
                "retention cursor forgot unfinished-writer coverage when changing keys");
    }
}
void AllocationFailure() {
    Table table(512u << 10, 128, 512u << 10);
    const uint8_t key = 1, value = 2;
    fail_mapping = 2;
    bool failed = false;
    try { (void)table.Put(&key, 1, &value, 1, 10); }
    catch (const std::bad_alloc&) { failed = true; }
    fail_mapping = 0;
    Require(failed && table.PublishedRecordCount() == 0 && !table.GetSequenceRange(),
            "failed payload/record allocation published a partial record");
    Require(table.Put(&key, 1, &value, 1, 11) == Table::PutResult::kInserted &&
            table.PublishedRecordCount() == 1, "failed allocation left a hole in the record log");
    table.ProtectSnapshotBoundary(12);
    Require(table.Put(&key, 1, &value, 1, 12) == Table::PutResult::kInserted,
            "history update after failed allocation was refused");
    const auto history = table.SnapshotSortedWithHistory(axiom::VersionRetention({12}));
    Require(history.size() == 2 && history[0].sequence_number() == 12 &&
            history[1].sequence_number() == 11, "history visited an incomplete record slot");
}
void BatchAppendFailure() {
    constexpr size_t budget = 512u << 10;
    Table first(budget, 128, budget), second(budget, 128, budget);
    const uint8_t key = 'k', old = 'a', value = 'b';
    Require(first.Put(&key, 1, &old, 1, 10) == Table::PutResult::kInserted, "batch seed failed");
    first.ProtectSnapshotBoundary(11);
    bool failed = false;
    try {
        Table::BatchAppend batch;
        Require(batch.Prepare(first, &key, 1, &value, 1, 0, axiom::RecordType::kPut, false, false) ==
                    Table::PutResult::kInserted, "private append failed");
        Require(first.PublishedRecordCount() == 1, "preparation exposed the private record log");
        fail_mapping = 2; // second shard arena succeeds, record extent fails
        batch.Prepare(second, &key, 1, &value, 1, 1, axiom::RecordType::kPut, false, false);
    } catch (const std::bad_alloc&) { failed = true; }
    fail_mapping = 0;
    Require(failed && first.PublishedRecordCount() == 1 && second.PublishedRecordCount() == 0 &&
            !second.GetSequenceRange(), "failed multi-shard preparation leaked records");
    std::vector<uint8_t> found;
    uint64_t seq = 0;
    Require(first.GetWithSeq(&key, 1, found, seq) && seq == 10 && found == std::vector<uint8_t>{old},
            "failed preparation changed an existing head");
    Require(first.GetMemoryUsage().BudgetedBytes() <= budget &&
            second.GetMemoryUsage().BudgetedBytes() <= budget, "failed preparation escaped accounting");
    {
        Table::BatchAppend batch;
        Require(batch.Prepare(first, &key, 1, &value, 1, 0, axiom::RecordType::kPut, false, false) ==
                    Table::PutResult::kInserted &&
                batch.Prepare(second, &key, 1, &value, 1, 1, axiom::RecordType::kPut, false, false) ==
                    Table::PutResult::kInserted, "retry after failed preparation did not fit");
        batch.Publish(100);
    }
    Require(first.PublishedRecordCount() == 2 && second.PublishedRecordCount() == 1,
            "failed preparation left a hole in the shared record log");
    const auto history = first.SnapshotSortedWithHistory(axiom::VersionRetention({11}));
    Require(history.size() == 2 && history[0].sequence_number() == 100 && history[1].sequence_number() == 10,
            "shared batch did not preserve old snapshot history");
    Require(second.GetWithSeq(&key, 1, found, seq) && seq == 101 && found == std::vector<uint8_t>{value},
            "shared batch ordinal was not rebased at publication");
}

void DeferredMergeHistory() {
    constexpr size_t budget = 512u << 10;
    Table table(budget, 128, budget);
    const uint8_t key = 'k', value = 'v';
    const auto put = [&](uint64_t seq, axiom::RecordType type) {
        return table.Put(&key, 1, &value, type == axiom::RecordType::kDelete ? 0 : 1, seq, type);
    };
    for (uint64_t i = 0; i < 2048; ++i)
        Require(put(i, axiom::RecordType::kPut) == Table::PutResult::kInserted, "merge base did not fit");
    const auto before = table.GetMemoryUsage();
    Require(put(2048, axiom::RecordType::kMerge) == Table::PutResult::kInserted, "first operand refused");
    auto records = table.SnapshotSorted();
    Require(records.size() == 2 && records[0].type() == axiom::RecordType::kMerge &&
        records[1].sequence_number() == 2047 && records[1].type() == axiom::RecordType::kPut,
        "no-snapshot flush lost the operand base");
    Require(table.GetMemoryUsage().flush_snapshot_reservation == 2 * sizeof(axiom::MemtableRecord) &&
        before.flush_snapshot_reservation == sizeof(axiom::MemtableRecord),
        "merge retained overwritten history before its base");
    table.ProtectSnapshotBoundary(2049);
    Require(put(2049, axiom::RecordType::kDelete) == Table::PutResult::kInserted &&
        put(2050, axiom::RecordType::kMerge) == Table::PutResult::kInserted, "second chain refused");
    records = table.SnapshotSortedWithHistory(axiom::VersionRetention({2049}));
    Require(records.size() == 4 && records[1].type() == axiom::RecordType::kDelete &&
        records[3].sequence_number() == 2047, "snapshot merge base/deletion was lost");
    records = table.SnapshotSorted();
    Require(records.size() == 2 && records[1].type() == axiom::RecordType::kDelete,
        "released snapshot retained an obsolete merge chain");
    uint64_t next = 2051;
    while (put(next, axiom::RecordType::kMerge) == Table::PutResult::kInserted) {
        Require(table.GetMemoryUsage().BudgetedBytes() <= budget, "merge history exceeded resident limit");
        Require(++next < 100000, "merge admission failed to apply backpressure");
    }
    records = table.SnapshotSorted();
    Require(records.size() == next - 2049 && records.back().type() == axiom::RecordType::kDelete &&
        records.capacity() * sizeof(axiom::MemtableRecord) <= table.GetMemoryUsage().flush_snapshot_reservation,
        "operand sort escaped funded history capacity");
    table.PrepareForPool(); table.Reset(budget, 128, budget);
    Require(!table.HasMergeOperands(), "recycled table retained merge flag");
    Require(put(0, axiom::RecordType::kPut) == Table::PutResult::kInserted &&
            put(1, axiom::RecordType::kMerge) == Table::PutResult::kInserted,
            "relative batch merge fixture failed");
    table.SetSequenceBaseForPublication(1000);
    records = table.SnapshotSortedWithHistory(axiom::VersionRetention({1001}));
    Require(records.size() == 2 && records.Sequence(records[0]) == 1001 &&
            records.Sequence(records[1]) == 1000, "publication base lost merge history boundary");
}
void BoundedOrderViews() {
    constexpr size_t budget = 512u << 10;
    Table table(budget, 128, budget);
    table.ProtectSnapshotBoundary(0);
    std::vector<std::shared_ptr<const Table::OrderIndexState>> readers;
    bool indexed = false, refused = false;
    for (size_t sequence = 0; sequence < budget / sizeof(axiom::MemtableSlot); ++sequence) {
        const auto key = "ordered/" + std::to_string(sequence);
        const auto value = std::to_string(sequence);
        const auto result = table.Put(reinterpret_cast<const uint8_t*>(key.data()), key.size(),
            reinterpret_cast<const uint8_t*>(value.data()), value.size(), sequence);
        if (result == Table::PutResult::kFull) break;
        Require(result == Table::PutResult::kInserted, "ordered-view insertion failed");
        if (table.PublishedRecordCount() % Table::kOrderBlockRecords == 0) {
            const auto before = table.GetMemoryUsage().order_index;
            auto view = table.OrderIndex(table.PublishedRecordCount());
            Require(table.GetMemoryUsage().BudgetedBytes() <= budget,
                    "index replacement or retained readers exceeded the resident limit");
            if (view && view->indexed_records == table.PublishedRecordCount()) {
                indexed = true;
                readers.push_back(std::move(view));
            } else {
                refused = true;
                Require(table.GetMemoryUsage().order_index == before,
                        "refused index build leaked private allocation charges");
            }
        }
        Require(table.GetMemoryUsage().BudgetedBytes() <= budget,
                "writes ignored retained ordered-view memory");
    }
    Require(indexed && refused && readers.size() > 1,
            "fixture missed index growth, retained views or capacity refusal");
    for (const auto& view : readers) {
        size_t count = 0;
        for (const auto& run : view->runs) {
            count += run.count;
            for (size_t i = 1; i < run.count; ++i)
                Require(!table.EntryLess(run.entries[i], run.entries[i - 1]),
                        "replacement changed a retained ordered view");
        }
        Require(count == view->indexed_records, "ordered view lost records");
    }
    const auto pinned = table.GetMemoryUsage().order_index;
    readers.clear();
    Require(table.GetMemoryUsage().order_index < pinned,
            "released index readers did not return their allocation charges");
    table.Reset(budget, 128, budget);
    Require(table.GetMemoryUsage().order_index == 0,
            "reset retained ordered-index allocation charges");
}
} // namespace
int main() {
    try {
        DeferredMergeHistory();
        BatchAppendFailure();
        AllocationFailure();
        BoundedHistory();
        BoundariesAndVisibility();
        BoundedOrderViews();
        std::cout << "PASS bounded memtable snapshot history, overwrite churn, types, empty keys and reuse\n";
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << '\n';
        return 1;
    }
}
