#include "flush_workspace.h"
#include "memtable.h"

#include <iostream>
#include <limits>
#include <stdexcept>

namespace {
void Require(bool okay, const char* why) {
    if (!okay) throw std::runtime_error(why);
}

void CheckLargeBatchAdmission() {
    using namespace axiom;
    // Actual rejected 32x batch from the saved run. Both legacy lane choices
    // exceed 512KiB; the same estimates fit their pre-admitted generation slice.
    for (size_t lanes : {2u, 4u}) {
        const auto estimate = EstimateFlushWorkspace(16, 23, 16, 1024,
            3035650400ULL, true, lanes);
        Require(estimate.has_value(), "ordinary large batch was invalid");
        Require(estimate->required_bytes > kLegacyFlushWorkspaceBytes,
                "fixture no longer reproduces the old size cutoff");
        Require(estimate->required_bytes <= kLegacyFlushWorkspaceBytes +
                    AdditionalFlushWorkspaceBytes(4080140288ULL),
                "32x grant cannot fund parallel production");
    }
    // The minimum and early large generation shapes at 16x, 32x and 64x.
    for (size_t multiplier : {16u, 32u, 64u}) {
        for (size_t units : {1u, 3u}) {
            const size_t grant = size_t{127504384} * multiplier * units;
            const auto estimate = EstimateFlushWorkspace(32, 23, 16, 1024,
                grant, true, 4);
            Require(estimate && estimate->required_bytes <=
                        kLegacyFlushWorkspaceBytes +
                            AdditionalFlushWorkspaceBytes(grant),
                    "scaled grant still hits the large-batch cliff");
        }
    }
    Require(AdditionalFlushWorkspaceBytes(4095) == 0,
            "tiny grants lost viable entry capacity");
    const size_t maximum = std::numeric_limits<size_t>::max();
    Require(AdditionalFlushWorkspaceBytes(maximum) <= maximum / 1024,
            "workspace carve-out overflowed or exceeded its share");
    Require(!EstimateFlushWorkspace(0, 23, 16, 1024, 10, true, 4) &&
            !EstimateFlushWorkspace(4097, 23, 16, 1024, 10, true, 4) &&
            !EstimateFlushWorkspace(16, 65537, 16, 1024, 10, true, 4) &&
            !EstimateFlushWorkspace(16, 23, 16, 0, 10, true, 4) &&
            !EstimateFlushWorkspace(16, 23, 16, 1024, 10, true, 3),
            "invalid geometry accepted");
    Require(!EstimateFlushWorkspace(4096, 65536, 16384, 1,
                std::numeric_limits<uint64_t>::max(), true, 4),
            "unrepresentable metadata bound wrapped into admission");
}

void CheckReservationOwnership() {
    using namespace axiom;
    MemtablePool::Instance().SetCapCount(0);
    constexpr size_t grant = 32u << 20;
    constexpr size_t shards = 4;
    MemtableBudgetController budget(2 * grant, grant, 4096 * shards);
    {
        auto first = budget.Reserve(grant);
        auto second = budget.Reserve(grant);
        const size_t extra = AdditionalFlushWorkspaceBytes(grant);
        MemtableSet a(shards, grant / shards, 128,
            (grant - extra) / shards, std::move(first), extra);
        MemtableSet b(shards, grant / shards, 128,
            (grant - extra) / shards, std::move(second), extra);
        const auto full = budget.GetSnapshot();
        Require(full.reserved_bytes == full.total_bytes &&
                    full.live_reservations == 2, "fixture did not saturate budget");
        // This borrowing path remains immediately available at 100% budget.
        // No Reserve/ReserveWorkspace call, token transfer or release is needed.
        Require(a.FlushWorkspaceBytes() + b.FlushWorkspaceBytes() == 2 * extra,
                "flushes did not retain independent funded allowances");
        const auto usage = a.GetMemoryUsage();
        Require(usage.flush_workspace_reservation == extra &&
                    usage.BudgetedBytes() <= a.ResidentBudgetBytes(),
                "workspace omitted from generation byte accounting");
        Memtable legacy(grant / shards, 128);
        Require(a.GetMemtables()[0]->GetMemoryUsage().slot_array ==
                    legacy.GetMemoryUsage().slot_array,
                "carve-out changed the original lookup geometry");
    }
    Require(budget.GetSnapshot().reserved_bytes == 0 &&
                budget.GetSnapshot().live_reservations == 0,
            "set teardown leaked its workspace charge");

    bool refused = false;
    try {
        auto token = budget.Reserve(grant);
        MemtableSet unfunded(shards, grant / shards, 128, grant / shards,
            std::move(token), AdditionalFlushWorkspaceBytes(grant));
    } catch (const std::invalid_argument&) { refused = true; }
    Require(refused && budget.GetSnapshot().reserved_bytes == 0,
            "double-spent set capacity was accepted or constructor leaked");
}
}  // namespace

int main() {
    try {
        CheckLargeBatchAdmission();
        CheckReservationOwnership();
    } catch (const std::exception& error) {
        std::cerr << "flush workspace: " << error.what() << '\n';
        return 1;
    }
    std::cout << "flush workspace: scaled admission, overflow, full-budget "
                 "borrowing and lifetime accounting passed\n";
}
