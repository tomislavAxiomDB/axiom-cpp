// Ordered scan views under resident-budget pressure: a geometric merge whose
// scratch no longer fits must not block publication of fresh pieces. Before,
// the whole build was refused (an exception from the charged allocator), the
// view stopped growing and every scan filtered the entire unindexed tail.
// Admission also funds one merge output, so with no reader retaining an older
// view no geometric merge is ever refused and the view keeps O(log N) runs.
#include "memtable.h"

#include <algorithm>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {
using Table = axiom::Memtable;
void Require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

struct Result { size_t records = 0, max_tail = 0, runs = 0; };

Result Fill(size_t budget, size_t build_every) {
    const uint64_t refusals = Table::OrderIndexMergeRefusals();
    Table table(budget, 128, budget);
    table.ProtectSnapshotBoundary(0);
    Result result;
    // The database checks IsFull() before every Put (slot occupancy as well as
    // bytes); a direct fixture must do the same and bound its loop.
    for (size_t sequence = 0; sequence < budget / sizeof(axiom::MemtableSlot) && !table.IsFull(); ++sequence) {
        const auto key = "pressure/" + std::to_string(sequence * 7919 % 1000003);
        // ~128-byte records (the constructor's expected entry size) so resident
        // bytes, not slot occupancy, end the memtable's life.
        const auto value = std::string(96, 'v') + std::to_string(sequence);
        const auto put = table.Put(reinterpret_cast<const uint8_t*>(key.data()), key.size(),
            reinterpret_cast<const uint8_t*>(value.data()), value.size(), sequence);
        if (put == Table::PutResult::kFull) break;
        Require(put == Table::PutResult::kInserted, "pressure insertion failed");
        const size_t published = table.PublishedRecordCount();
        if (published % build_every != 0) continue;
        const auto view = table.OrderIndex(published);
        const size_t indexed = view ? view->indexed_records : 0;
        result.max_tail = std::max(result.max_tail, published - indexed);
        Require(table.GetMemoryUsage().BudgetedBytes() <= budget,
                "ordered view exceeded the resident limit");
        // Full structural validation is O(view); sample it to keep the fixture linear.
        if (!view || published % 512 != 0) continue;
        size_t count = 0, position = 0;
        for (const auto& run : view->runs) {
            Require(run.first_index == position, "ordered runs lost contiguous coverage");
            position += run.count;
            count += run.count;
            for (size_t i = 1; i < run.count; ++i)
                Require(!table.EntryLess(run.entries[i], run.entries[i - 1]), "ordered run is not sorted");
        }
        Require(count == indexed, "ordered view lost records");
        result.runs = view->runs.size();
    }
    result.records = table.PublishedRecordCount();
    Require(Table::OrderIndexMergeRefusals() == refusals, "a funded geometric merge was refused");
    return result;
}
}  // namespace

int main() {
    try {
        constexpr size_t kBuildEvery = 16;
        size_t worst = 0;
        for (size_t budget = 320u << 10; budget <= (640u << 10); budget += 16u << 10) {
            const auto r = Fill(budget, kBuildEvery);
            worst = std::max(worst, r.max_tail);
            std::cout << "budget=" << (budget >> 10) << "KiB records=" << r.records
                      << " max_tail=" << r.max_tail << " runs=" << r.runs << '\n';
            // Pieces of the records published since the previous build always
            // fit while records still do, so the tail stays within a few builds.
            Require(r.max_tail <= 4 * kBuildEvery,
                    "a refused merge left published records unindexed");
        }
        std::cout << "PASS ordered views keep fresh pieces under budget pressure (worst tail "
                  << worst << ")\n";
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << '\n';
        return 1;
    }
}
