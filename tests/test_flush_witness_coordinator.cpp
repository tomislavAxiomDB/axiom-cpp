#include "flush_witness_coordinator.h"
#include "flush_sort_executor.h"

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>

namespace axiom::detail {

// State-based rendezvous, not timing-based assertions about producer progress.
struct FlushWitnessCoordinatorTestPeer {
    static bool WaitFor(FlushWitnessCoordinator& coordinator, size_t occupied,
                        size_t processing, size_t finished) {
        std::unique_lock<std::mutex> lock(coordinator.mutex_);
        return coordinator.changed_.wait_for(lock, std::chrono::seconds(5), [&] {
            size_t actual_occupied = 0, actual_processing = 0, actual_finished = 0;
            for (size_t lane = 0; lane < coordinator.lanes_; ++lane) {
                const auto& slot = coordinator.slots_[lane];
                actual_occupied += slot.occupied;
                actual_processing += slot.processing;
                actual_finished += slot.finished;
            }
            return actual_occupied == occupied && actual_processing == processing &&
                   actual_finished == finished;
        });
    }
};

}  // namespace axiom::detail

namespace {

using Coordinator = axiom::detail::FlushWitnessCoordinator;
using Peer = axiom::detail::FlushWitnessCoordinatorTestPeer;

class Event {
public:
    void Signal() {
        std::lock_guard<std::mutex> lock(mutex_);
        signaled_ = true;
        changed_.notify_all();
    }
    bool Wait() {
        std::unique_lock<std::mutex> lock(mutex_);
        return changed_.wait_for(lock, std::chrono::seconds(5), [&] { return signaled_; });
    }
private:
    std::mutex mutex_;
    std::condition_variable changed_;
    bool signaled_ = false;
};

bool Check(bool value, const char* message) {
    if (!value) std::cerr << message << '\n';
    return value;
}

template <size_t Lanes>
bool TestOverlappingProducers() {
    Coordinator coordinator(Lanes);
    std::array<std::array<uint64_t, 4>, Lanes> storage{};
    std::array<std::atomic<size_t>, Lanes> acknowledged{};
    std::atomic<bool> valid{true};
    Event callback_entered, release_callback;
    std::array<std::thread, Lanes> producers;
    for (size_t lane = 0; lane < producers.size(); ++lane) {
        producers[lane] = std::thread([&, lane] {
            for (size_t round = 0; round < 3; ++round) {
                storage[lane].fill(100 * lane + round);
                if (!coordinator.SubmitAndWait(lane,
                        "lane-" + std::to_string(lane) + "-" + std::to_string(round),
                        storage[lane].data(), storage[lane].size())) {
                    valid = false;
                    break;
                }
                ++acknowledged[lane];
            }
            coordinator.ProducerFinished(lane);
        });
    }
    bool ok = Check(Peer::WaitFor(coordinator, Lanes, 0, 0),
                    "producers did not publish independent slots");
    size_t callbacks = 0;
    std::array<size_t, Lanes> next_round{};
    bool consumer_result = false;
    std::thread consumer([&] {
        consumer_result = coordinator.Run([&](const std::string& id,
                                              const uint64_t* hashes, size_t count) {
            const size_t lane = id.at(5) - '0';
            if (lane >= storage.size() || count != storage[lane].size() ||
                hashes != storage[lane].data()) {
                valid = false;
                return false;
            }
            const uint64_t expected = 100 * lane + next_round[lane]++;
            if (callbacks++ == 0) {
                callback_entered.Signal();
                if (!release_callback.Wait()) valid = false;
            }
            for (size_t i = 0; i < count; ++i)
                if (hashes[i] != expected) valid = false;
            return valid.load();
        });
    });
    ok &= Check(callback_entered.Wait(), "witness callback did not start");
    ok &= Check(Peer::WaitFor(coordinator, Lanes, 1, 0),
                "callback did not exclusively own one of the queued spans");
    for (const auto& count : acknowledged)
        ok &= Check(count == 0,
                    "producer reclaimed data before witness acknowledgment");
    release_callback.Signal();
    if (!ok) coordinator.Abort();
    for (auto& producer : producers) producer.join();
    consumer.join();
    for (const auto& count : acknowledged) ok &= count == 3;
    return Check(ok && valid && consumer_result && callbacks == 3 * Lanes,
                 "overlapping witness production lost, duplicated, or reordered data");
}

template <size_t Lanes>
bool TestCallbackFailure(bool throws) {
    Coordinator coordinator(Lanes);
    std::array<uint64_t, Lanes> hashes{};
    std::array<bool, Lanes> submitted;
    submitted.fill(true);
    std::array<std::thread, Lanes> producers;
    for (size_t lane = 0; lane < producers.size(); ++lane) {
        producers[lane] = std::thread([&, lane] {
            submitted[lane] = coordinator.SubmitAndWait(
                lane, "segment-" + std::to_string(lane), &hashes[lane], 1);
            coordinator.ProducerFinished(lane);
        });
    }
    bool ok = Check(Peer::WaitFor(coordinator, Lanes, 0, 0),
                    "failure fixture did not queue all producers");
    size_t calls = 0;
    bool result = true, caught = false;
    try {
        result = coordinator.Run([&](const std::string&, const uint64_t*, size_t) {
            ++calls;
            if (throws) throw std::runtime_error("persistence failure");
            return false;
        });
    } catch (const std::runtime_error&) {
        caught = true;
    }
    coordinator.Abort();
    for (auto& producer : producers) producer.join();
    for (const bool success : submitted) ok &= !success;
    return Check(ok && calls == 1 &&
                 (throws ? caught : !caught && !result),
                 "failed callback did not cancel and release both producers");
}

template <size_t Lanes>
bool TestAbortPreservesBorrowedSpan() {
    Coordinator coordinator(Lanes);
    std::array<uint64_t, Lanes> hashes{};
    hashes.fill(71);
    std::array<std::atomic<bool>, Lanes> returned{};
    std::atomic<bool> valid{true};
    Event entered, release;
    std::array<std::thread, Lanes> producers;
    for (size_t lane = 0; lane < producers.size(); ++lane) {
        producers[lane] = std::thread([&, lane] {
            if (coordinator.SubmitAndWait(lane, "segment-" + std::to_string(lane),
                                          &hashes[lane], 1)) valid = false;
            hashes[lane] = 0;  // Legal immediately after SubmitAndWait returns.
            returned[lane] = true;
            coordinator.ProducerFinished(lane);
        });
    }
    bool ok = Check(Peer::WaitFor(coordinator, Lanes, 0, 0),
                    "abort fixture did not queue all spans");
    bool result = true;
    std::thread consumer([&] {
        result = coordinator.Run([&](const std::string& id,
                                     const uint64_t* data, size_t count) {
            if (id != "segment-0" || count != 1 || data != &hashes[0]) valid = false;
            entered.Signal();
            if (!release.Wait()) valid = false;
            if (*data != 71) valid = false;
            return true;
        });
    });
    ok &= Check(entered.Wait(), "abort fixture callback did not start");
    coordinator.Abort();
    ok &= Check(Peer::WaitFor(coordinator, 1, 1, Lanes - 1),
                "abort did not release the queued producer independently");
    bool queued_returned = true;
    for (size_t lane = 1; lane < Lanes; ++lane) queued_returned &= returned[lane];
    ok &= Check(!returned[0] && queued_returned,
                "abort released the active callback's borrowed span too soon");
    release.Signal();
    for (auto& producer : producers) producer.join();
    consumer.join();
    for (const auto& done : returned) ok &= done;
    return Check(ok && valid && !result,
                 "abort lifetime or callback result was incorrect");
}

bool TestFinishedAndEmptyProducers() {
    Coordinator coordinator;
    // An upstream failure with no submitted SST still retires its producer.
    coordinator.ProducerFinished(0);
    bool submitted = false;
    std::thread producer([&] {
        submitted = coordinator.SubmitAndWait(1, "empty-segment", nullptr, 0);
        coordinator.ProducerFinished(1);
    });
    size_t calls = 0;
    const bool result = coordinator.Run([&](const std::string& id,
                                           const uint64_t* hashes, size_t count) {
        ++calls;
        return id == "empty-segment" && hashes == nullptr && count == 0;
    });
    producer.join();
    Coordinator no_work(1);
    no_work.ProducerFinished(0);
    const bool empty_result = no_work.Run([&](const std::string&, const uint64_t*, size_t) {
        ++calls;
        return false;
    });
    bool rejected_duplicate = false;
    try { no_work.ProducerFinished(0); }
    catch (const std::logic_error&) { rejected_duplicate = true; }
    return Check(result && submitted && empty_result && calls == 1 && rejected_duplicate,
                 "empty or early-finished producer handling failed");
}

// Use the real bounded executor: both workers produce a final descriptor,
// then an unrelated queued task must run while persistence is deliberately
// held. The flush caller, unlike its workers, must not return before the
// callback relinquishes the outer-owned hashes, including on cancellation.
bool TestFinalWitnessReleasesWorkers(unsigned failure_mode) {
    Coordinator coordinator(2);
    axiom::FlushSortExecutor executor(2);
    std::array<std::array<uint64_t, 4>, 2> storage{};
    storage[0].fill(71);
    storage[1].fill(72);
    Event workers_entered, release_workers, callback_entered, release_callback;
    Event independent_ran;
    std::atomic<unsigned> entered{0}, callbacks{0};
    std::atomic<bool> valid{true}, returned{false}, independent_failed{false};
    bool result = false, caught = false;
    std::thread flush([&] {
        try {
            executor.RunCoordinated(2, [&](size_t lane) {
                if (entered.fetch_add(1) + 1 == 2) workers_entered.Signal();
                if (!release_workers.Wait()) valid = false;
                if (!coordinator.SubmitFinal(lane, "final-" + std::to_string(lane),
                                             storage[lane].data(), storage[lane].size()))
                    valid = false;
                coordinator.ProducerFinished(lane);
            }, [&] {
                result = coordinator.Run([&](const std::string& id,
                                              const uint64_t* hashes, size_t count) {
                    const size_t lane = id.at(6) - '0';
                    if (lane >= storage.size() || count != storage[lane].size() ||
                        hashes != storage[lane].data()) {
                        valid = false;
                        return false;
                    }
                    if (callbacks.fetch_add(1) == 0) {
                        callback_entered.Signal();
                        if (!release_callback.Wait()) valid = false;
                    }
                    for (size_t i = 0; i < count; ++i)
                        if (hashes[i] != 71 + lane) valid = false;
                    if (failure_mode == 2) throw std::runtime_error("final persistence failed");
                    return failure_mode != 1 && valid.load();
                });
            });
        } catch (const std::runtime_error&) { caught = true; }
        returned = true;
    });
    bool ok = Check(workers_entered.Wait(), "both final producers did not occupy workers");
    release_workers.Signal();
    ok &= Check(callback_entered.Wait(), "final witness callback did not start");
    ok &= Check(Peer::WaitFor(coordinator, 2, 1, 2),
                "final producers did not finish while their descriptors remained pending");
    if (failure_mode == 3) coordinator.Abort();
    std::thread independent([&] {
        try {
            executor.RunCoordinated(1, [&](size_t) { independent_ran.Signal(); }, [] {});
        } catch (...) { independent_failed = true; }
    });
    ok &= Check(independent_ran.Wait(),
                "pending final persistence retained workers needed by another task");
    ok &= Check(!returned, "flush returned while callback still borrowed its hashes");
    release_callback.Signal();
    independent.join();
    flush.join();
    ok &= valid && !independent_failed && returned;
    ok &= failure_mode == 0 ? result && !caught && callbacks == 2
        : failure_mode == 2 ? caught && callbacks == 1
        : !result && !caught && callbacks == 1;
    // Reclamation is legal only after the joined coordinator has returned.
    storage[0].fill(0);
    storage[1].fill(0);
    return Check(ok, "final witness progress, failure, or borrowed-span lifetime changed");
}

bool TestFinalDescriptorCannotBeReused() {
    Coordinator coordinator(1);
    bool ok = coordinator.SubmitFinal(0, "empty-final", nullptr, 0);
    coordinator.ProducerFinished(0);
    unsigned calls = 0;
    ok &= coordinator.Run([&](const std::string& name, const uint64_t* hashes, size_t count) {
        ++calls;
        return name == "empty-final" && hashes == nullptr && count == 0;
    });
    bool refused_final = false, refused_sync = false;
    try { (void)coordinator.SubmitFinal(0, "again", nullptr, 0); }
    catch (const std::logic_error&) { refused_final = true; }
    try { (void)coordinator.SubmitAndWait(0, "again", nullptr, 0); }
    catch (const std::logic_error&) { refused_sync = true; }
    return Check(ok && calls == 1 && refused_final && refused_sync,
                 "finished final descriptor was skipped or reused");
}

}  // namespace

int main() {
    if (!TestOverlappingProducers<2>() || !TestOverlappingProducers<4>() ||
        !TestCallbackFailure<2>(false) || !TestCallbackFailure<4>(false) ||
        !TestCallbackFailure<2>(true) || !TestCallbackFailure<4>(true) ||
        !TestAbortPreservesBorrowedSpan<2>() || !TestAbortPreservesBorrowedSpan<4>() ||
        !TestFinishedAndEmptyProducers() ||
        !TestFinalWitnessReleasesWorkers(0) || !TestFinalWitnessReleasesWorkers(1) ||
        !TestFinalWitnessReleasesWorkers(2) || !TestFinalWitnessReleasesWorkers(3) ||
        !TestFinalDescriptorCannotBeReused()) return 1;
    std::cout << "bounded flush witness coordinator tests passed\n";
    return 0;
}
