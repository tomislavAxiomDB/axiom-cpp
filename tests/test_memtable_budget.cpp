#include "memtable_budget.h"
#include "memtable.h"

#include <atomic>
#include <chrono>
#include <future>
#include <iostream>
#include <thread>
#include <utility>
#include <vector>

namespace {

    using Controller = axiom::MemtableBudgetController;

bool Expect(bool condition, const char* message) {
    if (condition) return true;
    std::cerr << message << '\n';
    return false;
}

}  // namespace

int main() {
    {
        Controller cancelling(128, 128, 64);
        auto retained = cancelling.Reserve(128);
        std::atomic<bool> cancel{false};
        std::promise<void> entered;
        auto entered_future = entered.get_future();
        auto admission = std::async(std::launch::async, [&] {
            bool announced = false;
            return cancelling.Reserve(128, [&] {
                if (!announced) { announced = true; entered.set_value(); }
                return cancel.load(std::memory_order_acquire);
            });
        });
        entered_future.wait();
        cancel.store(true, std::memory_order_release);
        cancelling.NotifyAdmissionWaiters();
        const bool ready = admission.wait_for(std::chrono::seconds(1)) == std::future_status::ready;
        if (!ready) retained.Reset(); // Never strand the fixture on failure.
        auto cancelled = admission.get();
        const auto state = cancelling.GetSnapshot();
        if (!Expect(ready && !cancelled && state.reserved_bytes == 128 &&
                    state.live_reservations == 1 && state.grant_count == 1,
                    "cancelled admission discarded or borrowed an existing owner's charge")) return 1;
    }
    // 1,024-byte pipeline, 128-byte viable minimum, 64-byte shard/page
    // alignment. Preferred 384-byte generations consume headroom as
    // 384+384+128+128 rather than statically forcing eight 128-byte
    // generations. The final two minima preserve write/flush overlap.
    Controller controller(1024, 128, 64);
    auto first = controller.Reserve(384);
    auto second = controller.Reserve(384);
    auto third = controller.Reserve(384);
    auto fourth = controller.Reserve(384);
    if (!Expect(first.bytes() == 384, "first grant was not preferred size") ||
        !Expect(second.bytes() == 384, "second grant was not preferred size") ||
        !Expect(third.bytes() == 128, "third grant did not preserve headroom") ||
        !Expect(fourth.bytes() == 128, "fourth grant did not shrink to headroom")) {
        return 1;
    }

    auto full = controller.GetSnapshot();
    if (!Expect(full.reserved_bytes == full.total_bytes,
                "reservations did not consume exact budget") ||
        !Expect(full.peak_reserved_bytes == full.total_bytes,
                "peak reservation accounting is wrong") ||
        !Expect(full.live_reservations == 4,
                "live reservation accounting is wrong")) {
        return 1;
    }

    // A fifth generation must block until ownership of an older generation
    // ends. Releasing one minimum generation wakes it and permits another
    // minimum grant.
    std::promise<void> entered;
    auto blocked = std::async(std::launch::async, [&] {
        entered.set_value();
        return controller.Reserve(384);
    });
    entered.get_future().wait();
    if (!Expect(blocked.wait_for(std::chrono::milliseconds(30)) ==
                    std::future_status::timeout,
                "reservation did not block at the hard byte limit")) {
        return 1;
    }
    fourth.Reset();
    if (!Expect(blocked.wait_for(std::chrono::seconds(1)) ==
                    std::future_status::ready,
                "reservation was not awakened by lifecycle release")) {
        return 1;
    }
    auto fifth = blocked.get();
    if (!Expect(fifth.bytes() == 128,
                "post-wakeup grant did not preserve successor headroom")) {
        return 1;
    }

    auto after_wait = controller.GetSnapshot();
    if (!Expect(after_wait.reserved_bytes <= after_wait.total_bytes,
                "hard byte bound was exceeded") ||
        !Expect(after_wait.wait_count == 1,
                "blocking reservation was not counted") ||
        !Expect(after_wait.wait_ns != 0,
                "blocking duration was not recorded") ||
        !Expect(after_wait.grant_count == 5,
                "reservation grants were not counted") ||
        !Expect(after_wait.shrunk_grant_count == 3,
                "headroom-shrunk grants were not counted") ||
        !Expect(after_wait.minimum_grant_bytes == 128 &&
                    after_wait.maximum_grant_bytes == 384,
                "grant range diagnostics are wrong")) {
        return 1;
    }

    // Reservation state is shared intentionally: exceptional object teardown
    // cannot leave a dangling controller pointer in a live MemtableSet.
    Controller::Reservation survivor;
    {
        Controller short_lived(512, 128, 64);
        survivor = short_lived.Reserve(256);
    }
    if (!Expect(survivor.bytes() == 256,
                "reservation did not safely outlive controller facade")) {
        return 1;
    }
    survivor.Reset();

    // The 768-byte memtable partition and 256-byte workspace partition exactly
    // fill a 1,024-byte resident pipeline limit. Neither side may borrow from
    // the other; this is what makes compaction admission independent of
    // memtable retirement.
    Controller partitioned_budget(768, 128, 64, 1024);
    auto workspace = partitioned_budget.ReserveWorkspace(250);
    auto shared_first = partitioned_budget.Reserve(800);
    auto shared_second = partitioned_budget.Reserve(800);
    const auto shared_full = partitioned_budget.GetSnapshot();
    if (!Expect(workspace.bytes() == 256,
                "workspace grant was not aligned upward") ||
        !Expect(shared_first.bytes() == 640 && shared_second.bytes() == 128,
                "memtable partition did not constrain memtable grants") ||
        !Expect(shared_full.memtable_limit_bytes == 768 &&
                    shared_full.total_bytes == 1024,
                "partitioned resident limits are wrong") ||
        !Expect(shared_full.reserved_bytes +
                        shared_full.workspace_reserved_bytes ==
                    shared_full.total_bytes,
                "combined resident cap was exceeded") ||
        !Expect(shared_full.workspace_peak_reserved_bytes == 256 &&
                    shared_full.workspace_live_reservations == 1 &&
                    shared_full.workspace_grant_count == 1,
                "workspace grant accounting is wrong")) {
        return 1;
    }
    workspace.Reset();
    const auto shared_released = partitioned_budget.GetSnapshot();
    if (!Expect(shared_released.workspace_reserved_bytes == 0 &&
                    shared_released.workspace_live_reservations == 0,
                "workspace reservation did not release through RAII")) {
        return 1;
    }

    // Regression for the workload deadlock: fill the memtable partition to
    // 100%, then admit a fold immediately. A later fold may wait for older fold
    // workspace, but releasing workspace must admit it while memtables remain
    // completely full.
    Controller saturated_budget(512, 128, 64, 1024);
    auto saturated_first = saturated_budget.Reserve(384);
    auto saturated_second = saturated_budget.Reserve(384);
    auto first_workspace = saturated_budget.ReserveWorkspace(384);
    auto second_workspace = saturated_budget.ReserveWorkspace(128);
    const auto saturated = saturated_budget.GetSnapshot();
    if (!Expect(saturated.reserved_bytes == 512 &&
                    saturated.workspace_reserved_bytes == 512,
                "full memtables did not coexist with dedicated workspace")) {
        return 1;
    }
    auto pending_workspace = std::async(std::launch::async, [&] {
        return saturated_budget.ReserveWorkspace(128);
    });
    const auto pending_deadline = std::chrono::steady_clock::now() +
                                  std::chrono::seconds(1);
    while (saturated_budget.GetSnapshot().pending_workspace_bytes == 0 &&
           std::chrono::steady_clock::now() < pending_deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    if (!Expect(saturated_budget.GetSnapshot().pending_workspace_bytes == 128,
                "workspace request did not publish pending priority") ||
        !Expect(pending_workspace.wait_for(std::chrono::milliseconds(20)) ==
                    std::future_status::timeout,
                "workspace request did not wait for older workspace")) {
        second_workspace.Reset();
        if (pending_workspace.valid()) pending_workspace.wait();
        return 1;
    }
    second_workspace.Reset();
    if (!Expect(pending_workspace.wait_for(std::chrono::seconds(1)) ==
                    std::future_status::ready,
                "workspace was not admitted after older workspace drained")) {
        return 1;
    }
    auto admitted_workspace = pending_workspace.get();
    const auto admitted = saturated_budget.GetSnapshot();
    if (!Expect(admitted_workspace.bytes() == 128 &&
                    admitted.workspace_reserved_bytes == 512 &&
                    admitted.reserved_bytes == 512,
                "post-drain partitioned-budget accounting is wrong") ||
        !Expect(admitted.workspace_wait_count == 1 &&
                    admitted.workspace_wait_ns != 0,
                "workspace wait was not recorded")) {
        return 1;
    }

    // Shutdown must cancel a pending fold admission without leaking pending
    // priority or fabricating a reservation.
    Controller cancel_budget(256, 128, 64, 512);
    auto cancel_blocker = cancel_budget.ReserveWorkspace(256);
    std::atomic<bool> cancel{false};
    auto canceled_workspace = std::async(std::launch::async, [&] {
        return cancel_budget.ReserveWorkspace(128, [&] {
            return cancel.load(std::memory_order_relaxed);
        });
    });
    const auto cancel_deadline = std::chrono::steady_clock::now() +
                                 std::chrono::seconds(1);
    while (cancel_budget.GetSnapshot().pending_workspace_bytes == 0 &&
           std::chrono::steady_clock::now() < cancel_deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    cancel.store(true, std::memory_order_relaxed);
    if (!Expect(canceled_workspace.wait_for(std::chrono::seconds(1)) ==
                    std::future_status::ready,
                "pending workspace did not observe cancellation")) {
        cancel_blocker.Reset();
        return 1;
    }
    auto canceled_token = canceled_workspace.get();
    cancel_blocker.Reset();
    const auto canceled = cancel_budget.GetSnapshot();
    if (!Expect(!canceled_token,
                "canceled workspace returned a live reservation") ||
        !Expect(canceled.pending_workspace_bytes == 0 &&
                    canceled.workspace_reserved_bytes == 0 &&
                    canceled.workspace_cancel_count == 1 &&
                    canceled.workspace_wait_count == 1,
                "workspace cancellation accounting is wrong")) {
        return 1;
    }

    // A smaller reservation must also produce smaller fixed lookup geometry.
    // Keeping the preferred generation's slots in a shrunken generation was
    // the exact failure mode that made earlier uniform-budget experiments save
    // almost no RSS.
    axiom::MemtablePool::Instance().SetCapCount(0);
    Controller geometry_budget(48u << 20, 16u << 20, 4u * 4096u);
    auto large_reservation = geometry_budget.Reserve(32u << 20);
    auto small_reservation = geometry_budget.Reserve(32u << 20);
    if (!Expect(large_reservation.bytes() == (32u << 20) &&
                    small_reservation.bytes() == (16u << 20),
                "geometry test did not create differently sized grants")) {
        return 1;
    }
    const size_t large_bytes = large_reservation.bytes();
    const size_t small_bytes = small_reservation.bytes();
    axiom::MemtableSet large_set(
        4, large_bytes / 4, 96, large_bytes / 4,
        std::move(large_reservation));
    axiom::MemtableSet small_set(
        4, small_bytes / 4, 96, small_bytes / 4,
        std::move(small_reservation));
    const auto large_memory = large_set.GetMemoryUsage();
    const auto small_memory = small_set.GetMemoryUsage();
    if (!Expect(small_memory.slot_array < large_memory.slot_array,
                "shrunken generation retained preferred slot geometry") ||
        !Expect(small_memory.record_directory < large_memory.record_directory,
                "shrunken generation retained preferred record geometry") ||
        !Expect(large_set.ResidentBudgetBytes() == (32u << 20) &&
                    small_set.ResidentBudgetBytes() == (16u << 20),
                "MemtableSet did not own its byte reservation")) {
        return 1;
    }

    // Keep the measured production lookup geometry. A page-rounded 134,144-slot
    // experiment raised occupancy to nearly 70% and materially regressed load.
    axiom::Memtable ycsb_geometry(11960320, 128);
    const auto ycsb_memory = ycsb_geometry.GetMemoryUsage();
    constexpr size_t expected_slots = 262144;
    if (!Expect(ycsb_memory.slot_array == expected_slots * sizeof(uint32_t),
                "YCSB slot geometry lost low-occupancy probe headroom") ||
        !Expect((expected_slots & (expected_slots - 1)) == 0,
                "YCSB slot geometry is not a power of two")) {
        return 1;
    }

    // The compact 32-byte record stores common lengths inline and prefixes
    // unusually large payloads with their full uint32 length. Exercise both
    // extended fields and an update that reuses the prefixed key.
    if (!Expect(sizeof(axiom::MemtableSlot) == 32,
                "memtable slot is not 32 bytes")) {
        return 1;
    }
    axiom::Memtable extended_lengths(2u << 20, 128, 4u << 20);
    std::vector<uint8_t> long_key(65535, 0x4b);
    std::vector<uint8_t> long_value(65536, 0x56);
    std::vector<uint8_t> replacement(70000, 0x52);
    std::vector<uint8_t> observed;
    uint64_t observed_sequence = 0;
    if (!Expect(extended_lengths.Put(
                    long_key.data(), long_key.size(), long_value.data(),
                    long_value.size(), 7) ==
                    axiom::Memtable::PutResult::kInserted,
                "extended-length insert failed") ||
        !Expect(extended_lengths.Get(long_key.data(), long_key.size(),
                                    observed) && observed == long_value,
                "extended-length value did not round-trip") ||
        !Expect(extended_lengths.Put(
                    long_key.data(), long_key.size(), replacement.data(),
                    replacement.size(), 8) ==
                    axiom::Memtable::PutResult::kInserted,
                "extended-length update failed") ||
        !Expect(extended_lengths.GetWithSeq(
                    long_key.data(), long_key.size(), observed,
                    observed_sequence) && observed == replacement &&
                    observed_sequence == 8,
                "extended-length update did not round-trip")) {
        return 1;
    }

    std::cout << "memtable byte budget test passed: peak="
              << after_wait.peak_reserved_bytes
              << " waits=" << after_wait.wait_count << '\n';
    return 0;
}
