#include "memtable_budget.h"
#include "memtable.h"

#include <chrono>
#include <future>
#include <iostream>
#include <utility>

namespace {

using Controller = axiom::MemtableBudgetController;

bool Expect(bool condition, const char* message) {
    if (condition) return true;
    std::cerr << message << '\n';
    return false;
}

}  // namespace

int main() {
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

    std::cout << "memtable byte budget test passed: peak="
              << after_wait.peak_reserved_bytes
              << " waits=" << after_wait.wait_count << '\n';
    return 0;
}
