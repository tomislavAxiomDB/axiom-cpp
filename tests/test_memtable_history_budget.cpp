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
    // Admission funds the record index (OrderIndexReserveBytes): a lookup may
    // build it, but only within that funding, so the budget does not move.
    Require(table.GetMemoryUsage().BudgetedBytes() == usage.BudgetedBytes(),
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
void IncrementalOrderReuse() {
    constexpr size_t budget = 512u << 10;
    Table table(budget, 128, budget);
    table.ProtectSnapshotBoundary(0);
    constexpr size_t blocks = 11;
    const size_t records = blocks * Table::kOrderBlockRecords;
    std::shared_ptr<const Table::OrderIndexState> previous;
    size_t newly_published_entries = 0;
    for (size_t sequence = 0; sequence < records; ++sequence) {
        const auto key = Key(sequence);
        const uint8_t value = static_cast<uint8_t>(sequence % 251);
        Require(table.Put(reinterpret_cast<const uint8_t*>(key.data()), key.size(),
                          &value, 1, sequence) == Table::PutResult::kInserted,
                "incremental ordered-view fixture did not fit");
        if (table.PublishedRecordCount() % Table::kOrderBlockRecords != 0) continue;
        auto view = table.OrderIndex(table.PublishedRecordCount());
        Require(view && view->indexed_records == table.PublishedRecordCount(),
                "incremental ordered-view build failed");
        size_t count = 0;
        for (const auto& run : view->runs) {
            count += run.count;
            const bool shared = previous && std::any_of(previous->runs.begin(), previous->runs.end(),
                [&](const auto& old) { return old.entries == run.entries; });
            if (!shared) newly_published_entries += run.count;
            for (size_t i = 1; i < run.count; ++i)
                Require(!table.EntryLess(run.entries[i], run.entries[i - 1]),
                        "incremental ordered run is not sorted");
        }
        Require(count == view->indexed_records && table.GetMemoryUsage().BudgetedBytes() <= budget,
                "incremental ordered view lost records or exceeded its budget");
        if (previous) {
            for (const auto& run : previous->runs)
                for (size_t i = 1; i < run.count; ++i)
                    Require(!table.EntryLess(run.entries[i], run.entries[i - 1]),
                            "incremental build modified a retained reader view");
        }
        previous = std::move(view);
    }
    // No search was counted, so no merge was paid for: every record entered
    // the index exactly once, in its fresh piece.
    Require(newly_published_entries == records,
            "incremental index recopied published pieces no search had paid for");
    // Historical point reads search every run and the tail, including empty
    // keys and versions whose newer head is invisible to the snapshot.
    for (uint64_t boundary : {uint64_t{17}, uint64_t{records / 2}, uint64_t{records}}) {
        for (uint64_t id = 0; id < 17; ++id) {
            const auto key = Key(id);
            uint64_t expected = boundary - 1;
            while (expected % 17 != id) --expected;
            std::vector<uint8_t> value;
            uint64_t sequence;
            Require(table.GetAtSequence(reinterpret_cast<const uint8_t*>(key.data()), key.size(),
                        boundary - 1, value, sequence) && sequence == expected &&
                        value == std::vector<uint8_t>{static_cast<uint8_t>(expected % 251)},
                    "incremental ordered view lost a historical point version");
        }
    }
    std::cout << "incremental-index records=" << records
              << " newly-published-entries=" << newly_published_entries << '\n';
}
void FreshOrderReuse() {
    constexpr size_t budget = 512u << 10;
    Table table(budget, 128, budget);
    table.ProtectSnapshotBoundary(0);
    const size_t target = Table::kOrderBlockRecords * 7;
    const std::vector<size_t> catchup{
        Table::kOrderBlockRecords + Table::kOrderBuildMinRecords,
        Table::kOrderBuildMinRecords,
        Table::kOrderBlockRecords / 3 + 1,
        2 * Table::kOrderBuildMinRecords + 1};
    std::shared_ptr<const Table::OrderIndexState> previous;
    std::shared_ptr<const Table::OrderIndexState> first_reader;
    size_t published = 0, catchup_step = 0, new_entries = 0;
    while (published < target) {
        const size_t increment = published < 2 * Table::kOrderBlockRecords ?
            Table::kOrderBuildMinRecords : catchup[catchup_step++ % catchup.size()];
        size_t end = std::min(target, published + increment);
        if (target != end && target - end < Table::kOrderBuildMinRecords) end = target;
        for (size_t sequence = published; sequence < end; ++sequence) {
            const auto key = Key(sequence);
            const uint8_t value = static_cast<uint8_t>(sequence % 251);
            Require(table.Put(reinterpret_cast<const uint8_t*>(key.data()), key.size(),
                              &value, 1, sequence) == Table::PutResult::kInserted,
                    "fresh ordered-run fixture did not fit");
        }
        using Fingerprint = std::vector<std::pair<uint64_t, uint32_t>>;
        const auto fingerprint = [](const auto& state) {
            Fingerprint result;
            if (state) for (const auto& run : state->runs)
                for (size_t i = 0; i < run.count; ++i)
                    result.emplace_back(static_cast<uint64_t>(run.entries[i].prefix),
                                        static_cast<uint32_t>(run.entries[i].id));
            return result;
        };
        const auto retained = fingerprint(previous);
        auto view = table.OrderIndex(table.PublishedRecordCount());
        Require(view && view->indexed_records == end,
                "fresh published records were left behind a full-block cutoff");
        Require(fingerprint(previous) == retained,
                "fresh append changed a reader-owned ordered array");
        size_t position = 0;
        std::vector<bool> seen(end, false);
        bool shares_previous = false;
        for (const auto& run : view->runs) {
            Require(run.first_index == position && run.count != 0,
                    "fresh runs lost contiguous publication coverage");
            // No search was counted, so every run is one fresh piece.
            Require(run.count <= Table::kOrderBlockRecords && run.search_cost == 0,
                    "variable catchup merged runs no search had paid for");
            const bool shared = previous && std::any_of(previous->runs.begin(), previous->runs.end(),
                [&](const auto& old) { return old.entries == run.entries; });
            shares_previous = shares_previous || shared;
            if (!shared) new_entries += run.count;
            for (size_t i = 0; i < run.count; ++i) {
                const size_t id = static_cast<size_t>(run.entries[i].id) - 1;
                Require(id >= position && id < position + run.count && !seen[id],
                        "fresh run duplicated or omitted a published record");
                seen[id] = true;
                if (i != 0) Require(!table.EntryLess(run.entries[i], run.entries[i - 1]),
                                    "fresh or merged run lost exact version order");
            }
            position += run.count;
        }
        Require(position == end && std::all_of(seen.begin(), seen.end(), [](bool v) { return v; }),
                "fresh view lost exact record coverage");
        if (end == 2 * Table::kOrderBuildMinRecords)
            Require(shares_previous, "small append recopied the prior immutable piece");
        Require(table.GetMemoryUsage().BudgetedBytes() <= budget,
                "fresh pieces, retained views or merge workspace exceeded the budget");
        if (!first_reader) first_reader = view;
        previous = std::move(view);
        published = end;
    }
    Require(new_entries == target,
            "small appends recopied published pieces instead of sharing them");
    Require(first_reader->indexed_records == Table::kOrderBuildMinRecords,
            "fresh builds replaced a retained first view");
    for (uint64_t boundary : {uint64_t{17}, uint64_t{target / 2}, uint64_t{target}}) {
        for (uint64_t id = 0; id < 17; ++id) {
            const auto key = Key(id);
            uint64_t expected = boundary - 1;
            while (expected % 17 != id) --expected;
            std::vector<uint8_t> value;
            uint64_t sequence;
            Require(table.GetAtSequence(reinterpret_cast<const uint8_t*>(key.data()), key.size(),
                boundary - 1, value, sequence) && sequence == expected &&
                value == std::vector<uint8_t>{static_cast<uint8_t>(expected % 251)},
                "fresh-run reuse lost a snapshot point version");
        }
    }
    std::cout << "fresh-index records=" << target << " newly-published-entries=" << new_entries << '\n';
}
// A run merges into its older neighbour exactly when the searches it has cost
// reach the merge's cost, and never before: four 512-record pieces, each
// search costing each run SearchSteps(512) = 10 comparisons, and a pair merge
// costing 1,024. 102 searches pay 1,020 (no merge); the 103rd pays 1,030 and
// merges both pairs; enough further searches consolidate one run.
void SearchPaidMerges() {
    constexpr size_t budget = 512u << 10;
    Table table(budget, 128, budget);
    table.ProtectSnapshotBoundary(0);
    constexpr size_t pieces = 4;
    const size_t records = pieces * Table::kOrderBlockRecords;
    for (size_t sequence = 0; sequence < records; ++sequence) {
        const auto key = Key(sequence * 7919 % 1000003);
        const uint8_t value = static_cast<uint8_t>(sequence % 251);
        Require(table.Put(reinterpret_cast<const uint8_t*>(key.data()), key.size(),
                          &value, 1, sequence) == Table::PutResult::kInserted,
                "search-paid merge fixture did not fit");
        if (table.PublishedRecordCount() % Table::kOrderBlockRecords == 0)
            Require(table.OrderIndex(table.PublishedRecordCount()) != nullptr, "piece build failed");
    }
    const auto check = [&](size_t runs, const char* why) {
        const auto view = table.OrderIndex(records);
        Require(view && view->indexed_records == records && view->runs.size() == runs, why);
        size_t position = 0;
        for (const auto& run : view->runs) {
            Require(run.first_index == position, "merged runs lost contiguous coverage");
            position += run.count;
            for (size_t i = 1; i < run.count; ++i)
                Require(!table.EntryLess(run.entries[i], run.entries[i - 1]), "merged run is not sorted");
        }
        Require(position == records, "merged runs lost records");
    };
    check(pieces, "unsearched pieces merged");
    const uint64_t pair_cost = Table::MergeSteps(Table::kOrderBlockRecords, Table::kOrderBlockRecords);
    const uint64_t steps = Table::SearchSteps(Table::kOrderBlockRecords);
    const uint64_t paid_at = (pair_cost + steps - 1) / steps;
    for (uint64_t search = 0; search + 1 < paid_at; ++search) table.CountOrderSearch();
    check(pieces, "a merge ran before its searches paid for it");
    table.CountOrderSearch();
    check(pieces / 2, "a merge whose searches paid for it did not run");
    for (size_t search = 0; search < 64 * records; ++search) table.CountOrderSearch();
    check(1, "a view searched far more often than it grows did not consolidate");
    std::cout << "search-paid merges: pair paid after " << paid_at << " searches\n";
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
            // Enough searches to pay for every merge, so each build replaces
            // runs the retained readers still hold.
            for (size_t search = 0; search < 4 * Table::kOrderBlockRecords; ++search)
                table.CountOrderSearch();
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
    // Readers retain every view, so superseded arrays outgrow the funded
    // index. One budget answers both ways: a build that does not fit is
    // refused (and leaks nothing, above), or admission already charges the
    // retained bytes and writes stop first.
    Require(indexed && readers.size() > 1 &&
            (refused || table.GetMemoryUsage().order_index_reservation == 0),
            "fixture missed index growth or retained-view pressure on the budget");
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

void OrderedBinaryKeys() {
    // This fixture deliberately makes cached prefixes equal while the exact
    // order depends on a suffix, an embedded zero, or the key's length.
    constexpr size_t budget = 512u << 10;
    Table table(budget, 128, budget);
    table.ProtectSnapshotBoundary(0);
    std::set<std::string> keys{std::string{}};
    for (size_t length : {1u, 7u, 8u, 9u, 31u, 32u, 33u}) {
        for (unsigned char fill : {0u, 0x80u, 0xffu}) {
            keys.emplace(length, static_cast<char>(fill));
            auto key = std::string(length, static_cast<char>(fill));
            key.back() = static_cast<char>(fill ^ 0x7fu);
            keys.insert(std::move(key));
        }
    }
    Model model;
    uint64_t sequence = keys.size() * 3;
    for (unsigned version = 0; version < 3; ++version) {
        for (auto it = keys.rbegin(); it != keys.rend(); ++it) {
            const auto type = sequence % 5 == 0 ? axiom::RecordType::kDelete :
                                                  axiom::RecordType::kPut;
            const std::string value = type == axiom::RecordType::kDelete ?
                std::string{} : std::to_string(sequence);
            Require(table.Put(reinterpret_cast<const uint8_t*>(it->data()), it->size(),
                reinterpret_cast<const uint8_t*>(value.data()), value.size(), sequence,
                type) == Table::PutResult::kInserted, "binary ordered fixture insertion failed");
            model[*it][sequence--] = {value, type};
        }
    }
    auto view = table.OrderIndex(table.PublishedRecordCount(), /*force=*/true);
    Require(view && view->indexed_records == table.PublishedRecordCount(),
            "binary ordered view was not built");
    std::vector<Table::OrderEntry> entries;
    for (const auto& run : view->runs)
        entries.insert(entries.end(), run.entries.get(), run.entries.get() + run.count);
    std::sort(entries.begin(), entries.end(), [&](const auto& a, const auto& b) {
        return table.EntryLess(a, b);
    });
    size_t position = 0;
    for (const auto& [key, versions] : model) {
        for (auto version = versions.rbegin(); version != versions.rend(); ++version) {
            Require(position < entries.size(), "binary ordered view lost a version");
            const auto& entry = entries[position++];
            const auto* record = table.RecordAtIndex(static_cast<size_t>(entry.id) - 1);
            Require(record->key_len() == key.size() &&
                    (key.empty() || std::memcmp(record->key, key.data(), key.size()) == 0) &&
                    table.Sequence(*record) == version->first && record->type() == version->second.type,
                    "cached prefix changed exact key order or descending version order");
            uint64_t prefix = 0;
            for (size_t byte = 0; byte < sizeof(prefix); ++byte)
                prefix = (prefix << 8) | (byte < key.size() ?
                    static_cast<unsigned char>(key[byte]) : 0u);
            Require(entry.prefix == prefix, "cached prefix changed byte order or padding");
            for (const auto& probe : keys) {
                const axiom::MemSpan span{reinterpret_cast<const uint8_t*>(probe.data()),
                                          static_cast<uint32_t>(probe.size())};
                Require(table.EntryKeyBelow(entry, Table::KeyPrefix(span.data, span.len), span) ==
                            (key.compare(probe) < 0),
                        "cached prefix changed a strict bound comparison");
            }
        }
    }
    Require(position == entries.size(), "binary ordered view added a version");
    Require(table.GetMemoryUsage().BudgetedBytes() <= budget,
            "binary ordered view exceeded its fixture budget");
}
} // namespace
int main() {
    try {
        DeferredMergeHistory();
        BatchAppendFailure();
        AllocationFailure();
        BoundedHistory();
        BoundariesAndVisibility();
        IncrementalOrderReuse();
        FreshOrderReuse();
        SearchPaidMerges();
        BoundedOrderViews();
        OrderedBinaryKeys();
        std::cout << "PASS bounded memtable snapshot history, overwrite churn, types, empty keys and reuse\n";
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << '\n';
        return 1;
    }
}
