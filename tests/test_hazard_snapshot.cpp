#include "hazard_snapshot.h"
#include <atomic>
#include <cstdlib>
#include <future>
#include <iostream>
#include <new>
#include <optional>
#include <stdexcept>
#include <thread>

namespace { thread_local bool forbid_allocation = false; }
void* operator new(std::size_t size) {
    if (forbid_allocation) throw std::bad_alloc();
    if (void* p = std::malloc(size ? size : 1)) return p;
    throw std::bad_alloc();
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }

namespace {
std::atomic<unsigned> live{0};
struct View {
    explicit View(unsigned v) : value(v), inverse(~v) { ++live; }
    ~View() { --live; }
    const unsigned value, inverse;
};
using Domain = axiom::HazardSnapshot<View>;
void Check(bool good, const char* why) { if (!good) throw std::runtime_error(why); }
}
int main() {
    try {
        {
            Domain domain;
            domain.Publish(std::make_unique<View>(0));
            Domain::Lease lease;
            Domain::Guard held(domain, lease);
            domain.Publish(std::make_unique<View>(1));
            std::optional<Domain::PreparedPublication> ready(
                domain.PreparePublication(std::make_unique<View>(2)));
            auto released = std::async(std::launch::async, [&] { held.Reset(); });
            const bool independent = released.wait_for(std::chrono::seconds(2)) ==
                                     std::future_status::ready;
            if (!independent) ready.reset(); // Unblock a regressed implementation before joining.
            released.get();
            Check(independent && domain.RetiredCount() == 0,
                  "prepared publisher blocked prior reader reclamation");
            // Registration may grow after reservation. Commit still must not
            // allocate, and must observe this reader of the preceding image.
            Domain::Lease late_lease;
            Domain::Guard late(domain, late_lease);
            forbid_allocation = true;
            auto garbage = ready->Commit();
            forbid_allocation = false;
            Check(late->value == 1 && !late.Current(), "late registration lost its owner");
            late.Reset();
            Check(domain.RetiredCount() == 0, "committed handoff retained released owner");
            {
                auto aborted = domain.PreparePublication(std::make_unique<View>(3));
            }
            Domain::Guard current(domain, lease);
            Check(current->value == 2, "aborted preparation published an owner");
        }
        Check(live == 0, "prepared publication leaked views");
        {
            Domain domain;
            domain.Publish(std::make_unique<View>(0));
            Domain::Lease lease;
            Domain::Guard old(domain, lease);
            for (unsigned n = 1; n <= 1000; ++n) {
                auto freed = domain.Publish(std::make_unique<View>(n));
                Check(old->value == 0 && old->inverse == ~0u, "pinned view mutated");
                Check(domain.RetiredCount() == 1, "stalled reader accumulated publications");
                Check(!old.Current(), "withdrawn view still current");
            }
            {
                Domain::Guard nested(domain, lease);
                Check(nested->value == 1000, "nested guard did not see current view");
                domain.Publish(std::make_unique<View>(1001));
                Check(domain.RetiredCount() == 2, "nested guard overwrote outer hazard");
                Check(old->value == 0 && nested->value == 1000, "nested publication lost ownership");
            }
            domain.Collect(); Check(domain.RetiredCount() == 1, "nested view was not reclaimable");
            old.Reset();
            Check(domain.RetiredCount() == 0 && live == 1, "released view retained");

            std::promise<void> held, release;
            auto resume = release.get_future().share();
            auto reader = std::async(std::launch::async, [&] {
                Domain::Lease local; Domain::Guard guard(domain, local);
                held.set_value(); resume.wait();
                Check(guard->value == 1001, "publication invalidated held reader");
            });
            held.get_future().wait();
            for (unsigned n = 1002; n <= 2000; ++n) {
                domain.Publish(std::make_unique<View>(n));
                Check(domain.RetiredCount() == 1, "held reader blocked bounded reclamation");
            }
            release.set_value(); reader.get();
            Check(domain.RetiredCount() == 0, "completed reader retained a view");

            std::atomic<bool> stop{false}, corrupt{false};
            std::thread readers[4];
            for (auto& thread : readers) thread = std::thread([&] {
                Domain::Lease local;
                while (!stop.load(std::memory_order_acquire)) {
                    Domain::Guard guard(domain, local);
                    if (guard->inverse != ~guard->value) corrupt.store(true);
                }
            });
            for (unsigned n = 2001; n <= 12000; ++n) domain.Publish(std::make_unique<View>(n));
            stop.store(true, std::memory_order_release);
            for (auto& thread : readers) thread.join();
            domain.Collect();
            Check(!corrupt && domain.RetiredCount() == 0, "concurrent replacement violated view lifetime");
        }
        Check(live == 0, "publication domain leaked views");
        std::cout << "hazard snapshot PASS\n";
    } catch (const std::exception& error) {
        std::cerr << "hazard snapshot FAIL: " << error.what() << '\n'; return 1;
    }
}
