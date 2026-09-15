#include "coalesced_publication.h"

#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

using axiom::detail::CoalescedPublication;
constexpr auto kTimeout = std::chrono::seconds(5);

void Require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << "coalesced publication: " << message << '\n';
        std::abort();
    }
}

template <typename Predicate>
void WaitFor(std::condition_variable& changed,
             std::unique_lock<std::mutex>& lock, Predicate predicate,
             const char* message) {
    Require(changed.wait_for(lock, kTimeout, predicate), message);
}

void WaitForRequests(CoalescedPublication& publication, uint64_t count) {
    const auto deadline = std::chrono::steady_clock::now() + kTimeout;
    while (publication.GetStats().requests < count &&
           std::chrono::steady_clock::now() < deadline)
        std::this_thread::yield();
    Require(publication.GetStats().requests == count,
            "caller could not enqueue while a publication was gated");
}

void CheckSingleCallerAndBorrowedCallbacks() {
    CoalescedPublication publication;
    unsigned applied = 0, published = 0;
    for (unsigned ordinal = 0; ordinal < 32; ++ordinal) {
        // A mutable move-only temporary must be borrowed, never copied into
        // an owning callback wrapper or retained after Run returns.
        publication.Run(
            [payload = std::make_unique<unsigned>(ordinal), &applied]() mutable {
                Require(payload && *payload == applied,
                        "borrowed callable was lost or replayed");
                ++applied;
                payload.reset();
            },
            [&] {
                Require(applied == published + 1,
                        "single caller published before preparing");
                ++published;
            });
    }
    const auto stats = publication.GetStats();
    Require(applied == 32 && published == 32 && stats.requests == 32 &&
                stats.cohorts == 32 && stats.max_cohort == 1,
            "single caller waited for a nonexistent cohort or lost an update");
    Require(stats.queue_wait_ns == 0 && stats.work_ns == 0,
            "disabled publication timing recorded durations");
    Require(publication.mutex_address() != nullptr,
            "diagnostic mutex identity is absent");
}

void CheckGatedCohortsAndLeaderReturn() {
    CoalescedPublication publication(true);
    const auto begin = std::chrono::steady_clock::now();
    std::mutex mutex;
    std::condition_variable changed;
    std::array<bool, 3> release{};
    std::array<unsigned, 5> visits{};
    std::vector<unsigned> order;
    std::vector<unsigned> snapshots;
    unsigned applied_mask = 0, returned_mask = 0;

    auto publish = [&] {
        std::unique_lock<std::mutex> lock(mutex);
        const size_t cohort = snapshots.size();
        Require(cohort < release.size(), "unexpected extra publication");
        snapshots.push_back(applied_mask);
        changed.notify_all();
        WaitFor(changed, lock, [&] { return release[cohort]; },
                "gated publication was not released");
    };
    auto caller = [&](unsigned ordinal) {
        std::array<uint64_t, 8> borrowed_payload;
        borrowed_payload.fill(ordinal + 1);
        uint64_t published_frontier = 0;
        publication.Run([&] {
            std::lock_guard<std::mutex> lock(mutex);
            Require((returned_mask & (1u << ordinal)) == 0,
                    "prepare referenced an already-returned caller");
            for (uint64_t word : borrowed_payload)
                Require(word == ordinal + 1, "borrowed stack data was invalid");
            ++visits[ordinal];
            order.push_back(ordinal);
            applied_mask |= 1u << ordinal;
            published_frontier = borrowed_payload.front();
        }, publish);
        // Completion itself must synchronize a different leader's writes to
        // caller-local results, before any journal frontier can consume them.
        Require(published_frontier == ordinal + 1,
                "completion did not publish the caller's prepared frontier");
        borrowed_payload.fill(UINT64_MAX);
        {
            std::lock_guard<std::mutex> lock(mutex);
            returned_mask |= 1u << ordinal;
        }
        changed.notify_all();
    };

    std::array<std::thread, 5> workers;
    workers[0] = std::thread(caller, 0);
    {
        std::unique_lock<std::mutex> lock(mutex);
        WaitFor(changed, lock, [&] { return snapshots.size() == 1; },
                "first publication did not start");
        Require(returned_mask == 0, "caller returned before publication");
    }
    workers[1] = std::thread(caller, 1);
    WaitForRequests(publication, 2);
    workers[2] = std::thread(caller, 2);
    WaitForRequests(publication, 3);
    {
        std::lock_guard<std::mutex> lock(mutex);
        Require(applied_mask == 1, "arrival modified a detached cohort");
        release[0] = true;
    }
    changed.notify_all();
    {
        std::unique_lock<std::mutex> lock(mutex);
        WaitFor(changed, lock, [&] { return snapshots.size() == 2; },
                "pending requests did not elect a successor leader");
        WaitFor(changed, lock, [&] { return (returned_mask & 1u) != 0; },
                "first leader continued into its successor's gated cohort");
        Require(snapshots[1] == 7 && returned_mask == 1,
                "cohort failed to publish all prepares before returning");
    }
    workers[3] = std::thread(caller, 3);
    WaitForRequests(publication, 4);
    workers[4] = std::thread(caller, 4);
    WaitForRequests(publication, 5);
    {
        std::lock_guard<std::mutex> lock(mutex);
        Require(applied_mask == 7, "next cohort prepared during publication");
        release[1] = true;
    }
    changed.notify_all();
    {
        std::unique_lock<std::mutex> lock(mutex);
        WaitFor(changed, lock, [&] { return snapshots.size() == 3; },
                "second pending cohort did not publish");
        WaitFor(changed, lock, [&] { return returned_mask == 7; },
                "second leader retained work after completing its cohort");
        Require(snapshots[2] == 31,
                "later union omitted an already published update");
        release[2] = true;
    }
    changed.notify_all();
    for (auto& worker : workers) worker.join();
    const auto stats = publication.GetStats();
    const uint64_t elapsed_ns = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - begin).count());
    Require(returned_mask == 31 && order == std::vector<unsigned>({0, 1, 2, 3, 4}) &&
                snapshots == std::vector<unsigned>({1, 7, 31}) &&
                stats.requests == 5 && stats.cohorts == 3 && stats.max_cohort == 2,
            "FIFO cohort ownership or publication count changed");
    // Durations may be zero on a coarse clock. Their enclosing bounds still
    // catch unsigned underflow and counting cohort work once per follower.
    Require(stats.work_ns <= elapsed_ns &&
                stats.queue_wait_ns <= elapsed_ns * stats.requests,
            "timed publication escaped its measured interval");
    for (unsigned count : visits) Require(count == 1, "request was lost or replayed");
}

void CheckFailureDrainsAllCallers(bool fail_prepare) {
    CoalescedPublication publication;
    std::mutex mutex;
    std::condition_variable changed;
    bool first_publishing = false, release_first = false;
    bool failure_entered = false, release_failure = false;
    unsigned publishes = 0, returned = 0;
    std::array<unsigned, 5> prepares{};
    std::array<std::string, 5> errors;
    const std::string expected = fail_prepare ? "prepare failure" : "publish failure";

    auto fail = [&] {
        std::unique_lock<std::mutex> lock(mutex);
        failure_entered = true;
        changed.notify_all();
        WaitFor(changed, lock, [&] { return release_failure; },
                "failure callback was not released");
        throw std::runtime_error(expected);
    };
    auto publish = [&] {
        std::unique_lock<std::mutex> lock(mutex);
        ++publishes;
        if (publishes == 1) {
            first_publishing = true;
            changed.notify_all();
            WaitFor(changed, lock, [&] { return release_first; },
                    "initial successful publication was not released");
            return;
        }
        Require(!fail_prepare && publishes == 2,
                "publication ran after failed prepare or was replayed");
        lock.unlock();
        fail();
    };
    auto caller = [&](unsigned ordinal) {
        try {
            publication.Run([&] {
                ++prepares[ordinal];
                if (fail_prepare && ordinal == 1) fail();
            }, publish);
        } catch (const std::exception& error) {
            errors[ordinal] = error.what();
        }
        {
            std::lock_guard<std::mutex> lock(mutex);
            ++returned;
        }
        changed.notify_all();
    };

    std::array<std::thread, 5> workers;
    workers[0] = std::thread(caller, 0);
    {
        std::unique_lock<std::mutex> lock(mutex);
        WaitFor(changed, lock, [&] { return first_publishing; },
                "initial successful publication did not start");
    }
    workers[1] = std::thread(caller, 1);
    WaitForRequests(publication, 2);
    workers[2] = std::thread(caller, 2);
    WaitForRequests(publication, 3);
    {
        std::lock_guard<std::mutex> lock(mutex);
        release_first = true;
    }
    changed.notify_all();
    {
        std::unique_lock<std::mutex> lock(mutex);
        WaitFor(changed, lock, [&] { return failure_entered; },
                "second cohort did not reach its injected failure");
    }
    workers[3] = std::thread(caller, 3);
    WaitForRequests(publication, 4);
    workers[4] = std::thread(caller, 4);
    WaitForRequests(publication, 5);
    {
        std::lock_guard<std::mutex> lock(mutex);
        release_failure = true;
    }
    changed.notify_all();
    {
        std::unique_lock<std::mutex> lock(mutex);
        WaitFor(changed, lock, [&] { return returned == workers.size(); },
                "publication failure stranded a detached or pending caller");
    }
    for (auto& worker : workers) worker.join();
    Require(errors[0].empty(), "later failure poisoned a completed cohort");
    for (size_t ordinal = 1; ordinal < errors.size(); ++ordinal)
        Require(errors[ordinal] == expected, "waiter lost the publication exception");
    Require(prepares[0] == 1 && prepares[1] == 1 &&
                prepares[2] == (fail_prepare ? 0u : 1u) &&
                prepares[3] == 0 && prepares[4] == 0 &&
                publishes == (fail_prepare ? 1u : 2u),
            "failed or pending requests were replayed");

    bool future_called = false, future_failed = false;
    try {
        publication.Run([&] { future_called = true; },
                        [&] { future_called = true; });
    } catch (const std::exception& error) {
        future_failed = error.what() == expected;
    }
    const auto stats = publication.GetStats();
    Require(future_failed && !future_called && stats.requests == 5 &&
                stats.cohorts == 2 && stats.max_cohort == 2,
            "poisoned coordinator accepted a future request");
}

}  // namespace

int main() {
    CheckSingleCallerAndBorrowedCallbacks();
    CheckGatedCohortsAndLeaderReturn();
    CheckFailureDrainsAllCallers(true);
    CheckFailureDrainsAllCallers(false);
    std::cout << "coalesced publication ownership, FIFO cohorts and failures passed\n";
}
