#include "flush_sort_executor.h"

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <memory>
#include <mutex>
#include <new>
#include <stdexcept>
#include <thread>
#include <vector>

#include <unistd.h>

// Only the submitting test thread injects allocation failure. Existing worker
// tasks and their application state continue normally while deque growth fails.
thread_local int allocations_until_failure = -1;
void* operator new(std::size_t bytes) {
    if (allocations_until_failure == 0) throw std::bad_alloc();
    if (allocations_until_failure > 0) --allocations_until_failure;
    if (void* p = std::malloc(bytes == 0 ? 1 : bytes)) return p;
    throw std::bad_alloc();
}
void* operator new[](std::size_t bytes) { return ::operator new(bytes); }
void operator delete(void* p) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t) noexcept { std::free(p); }

namespace {

void Require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

template <class Predicate>
bool Wait(std::condition_variable& cv, std::unique_lock<std::mutex>& lock,
          Predicate predicate) {
    return cv.wait_for(lock, std::chrono::seconds(5), predicate);
}

void CheckRendezvous() {
    axiom::FlushSortExecutor executor(2);
    const auto caller = std::this_thread::get_id();
    std::mutex mutex;
    std::condition_variable cv;
    std::array<unsigned, 2> output{};
    std::array<uint64_t, 2> queue_wait_ns{UINT64_MAX, UINT64_MAX};
    std::array<bool, 2> queue_timing_valid{};
    std::array<std::thread::id, 2> worker_ids;
    size_t entered = 0;
    bool release = false;
    bool witnessed = false;
    const auto before_enqueue = std::chrono::steady_clock::now();
    executor.RunCoordinated(2, [&](size_t ordinal) {
        const auto outer_elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - before_enqueue).count();
        queue_timing_valid[ordinal] = queue_wait_ns[ordinal] <=
            static_cast<uint64_t>(outer_elapsed);
        // Separate objects need no common writer lock. The following mutex
        // release publishes each completed slot to the coordinator.
        output[ordinal] = static_cast<unsigned>(ordinal + 41);
        worker_ids[ordinal] = std::this_thread::get_id();
        std::unique_lock<std::mutex> lock(mutex);
        ++entered;
        cv.notify_all();
        if (!Wait(cv, lock, [&] { return release; }))
            throw std::runtime_error("coordinator never released producer");
    }, [&] {
        std::unique_lock<std::mutex> lock(mutex);
        witnessed = std::this_thread::get_id() == caller &&
            Wait(cv, lock, [&] { return entered == 2; }) &&
            output[0] == 41 && output[1] == 42;
        release = true;
        cv.notify_all();
    }, queue_wait_ns.data());
    Require(witnessed && worker_ids[0] != caller && worker_ids[1] != caller &&
                worker_ids[0] != worker_ids[1],
            "coordinator did not overlap two bounded worker bodies");
    Require(queue_timing_valid[0] && queue_timing_valid[1],
            "queue timing was not written before execution or exceeded dispatch interval");
}

void CheckConcurrentCallers() {
    axiom::FlushSortExecutor executor(2);
    struct State { size_t entered = 0; bool release = false; };
    std::array<State, 3> states{};
    std::array<std::array<unsigned, 4>, 3> visits{};
    std::mutex mutex;
    std::condition_variable cv;
    size_t coordinators = 0;
    std::atomic<unsigned> active{0}, peak{0}, failures{0};
    std::array<std::thread, 3> callers;
    for (size_t job = 0; job < callers.size(); ++job) {
        callers[job] = std::thread([&, job] {
            try {
                executor.RunCoordinated(4, [&](size_t ordinal) {
                    const unsigned now = active.fetch_add(1) + 1;
                    unsigned previous = peak.load();
                    while (previous < now &&
                           !peak.compare_exchange_weak(previous, now)) {}
                    ++visits[job][ordinal];
                    std::unique_lock<std::mutex> lock(mutex);
                    ++states[job].entered;
                    cv.notify_all();
                    const bool okay = Wait(cv, lock, [&] {
                        return states[job].release;
                    });
                    active.fetch_sub(1);
                    if (!okay) throw std::runtime_error("concurrent task timed out");
                }, [&] {
                    std::unique_lock<std::mutex> lock(mutex);
                    ++coordinators;
                    cv.notify_all();
                    // Do not wait for every queued ordinal: only two physical
                    // workers exist. Establish actual overlap before releasing
                    // any initial wave. Otherwise a legal scheduler can finish
                    // every tiny task on one worker before the second runs,
                    // making the later peak==2 assertion nondeterministic.
                    const bool okay = Wait(cv, lock, [&] {
                        return coordinators == callers.size() &&
                               peak.load() == 2 &&
                               states[job].entered != 0;
                    });
                    states[job].release = true;
                    cv.notify_all();
                    if (!okay) throw std::runtime_error("concurrent coordinator timed out");
                });
            } catch (...) { failures.fetch_add(1); }
        });
    }
    for (auto& caller : callers) caller.join();
    Require(failures.load() == 0 && active.load() == 0 && peak.load() == 2,
            "concurrent callers exceeded/shared workers incorrectly");
    for (const auto& job : visits)
        for (unsigned count : job) Require(count == 1, "ordinal not executed once");
}

struct TaskFailure {};
struct CoordinatorFailure {};

void CheckErrorsJoin() {
    axiom::FlushSortExecutor executor(2);
    std::array<std::atomic<unsigned>, 17> visits{};
    bool task_error = false;
    try {
        executor.RunCoordinated(visits.size(), [&](size_t ordinal) {
            visits[ordinal].fetch_add(1);
            if (ordinal == 0) throw TaskFailure{};
        }, [] {});
    } catch (const TaskFailure&) { task_error = true; }
    Require(task_error, "task error lost");
    for (auto& count : visits) {
        Require(count.load() == 1, "task error escaped before sibling join");
        count.store(0);
    }

    bool coordinator_error = false;
    try {
        executor.RunCoordinated(visits.size(), [&](size_t ordinal) {
            visits[ordinal].fetch_add(1);
            if (ordinal == 0) throw TaskFailure{};
        }, [] { throw CoordinatorFailure{}; });
    } catch (const CoordinatorFailure&) { coordinator_error = true; }
    Require(coordinator_error, "coordinator error lost or wrong precedence");
    for (const auto& count : visits)
        Require(count.load() == 1, "coordinator error escaped before sibling join");
}

void CheckAdmissionRollback() {
    axiom::FlushSortExecutor executor(2);
    std::mutex mutex;
    std::condition_variable cv;
    size_t entered = 0;
    bool release = false;
    std::atomic<unsigned> original_done{0};
    std::atomic<bool> original_failed{false};
    std::thread original([&] {
        try {
            executor.RunCoordinated(4, [&](size_t) {
                std::unique_lock<std::mutex> lock(mutex);
                ++entered;
                cv.notify_all();
                if (!Wait(cv, lock, [&] { return release; }))
                    throw std::runtime_error("rollback fixture release timed out");
                original_done.fetch_add(1);
            }, [] {});
        } catch (...) { original_failed.store(true); }
    });
    bool established;
    {
        std::unique_lock<std::mutex> lock(mutex);
        established = Wait(cv, lock, [&] { return entered == 2; });
    }
    // Two original ordinals remain queued. Permit one allocation, then fail a
    // later deque expansion, so a genuine appended prefix must be rolled back
    // without removing either pre-existing ordinal.
    std::atomic<unsigned> rejected_visits{0};
    unsigned coordinator_calls = 0;
    const std::function<void(size_t)> task = [&](size_t) { rejected_visits.fetch_add(1); };
    const std::function<void()> coordinator = [&] { ++coordinator_calls; };
    bool refused = false;
    allocations_until_failure = 1;
    try {
        executor.RunCoordinated(4096, task, coordinator);
    } catch (const std::bad_alloc&) {
        refused = true;
    } catch (...) {
        // Restore allocation before unwinding/joining any application state.
    }
    allocations_until_failure = -1;
    {
        std::lock_guard<std::mutex> lock(mutex);
        release = true;
    }
    cv.notify_all();
    original.join();
    std::atomic<unsigned> reused{0};
    executor.RunCoordinated(2, [&](size_t) { reused.fetch_add(1); }, [] {});
    Require(established && refused && !original_failed.load() &&
                original_done.load() == 4 && rejected_visits.load() == 0 &&
                coordinator_calls == 0 && reused.load() == 2,
            "transactional admission damaged another batch or published a prefix");
}

void CheckInlineAndValidation() {
    axiom::FlushSortExecutor serial(1);
    unsigned calls = 0;
    serial.RunCoordinated(0, {}, [&] { ++calls; });
    bool refused = false;
    try {
        serial.RunCoordinated(1, [&](size_t) { ++calls; }, [&] { ++calls; });
    } catch (const std::invalid_argument&) { refused = true; }
    Require(refused && calls == 1, "inline-only executor accepted a waiting task");
    Require(serial.BuildSortedSnapshots({}).empty(), "empty inline sort changed");
    axiom::FlushSortExecutor parallel(2);
    for (auto* executor : {&serial, &parallel}) {
        bool null_refused = false;
        try { (void)executor->BuildSortedSnapshots({nullptr}); }
        catch (const std::invalid_argument&) { null_refused = true; }
        Require(null_refused, "snapshot null-input validation changed");
    }
}

void CheckSnapshotKeyLengths() {
    std::array<std::unique_ptr<axiom::Memtable>, 3> owned;
    std::vector<axiom::Memtable*> memtables;
    for (auto& memtable : owned) {
        memtable = std::make_unique<axiom::Memtable>(1u << 20, 96);
        memtables.push_back(memtable.get());
    }
    const auto put = [&](size_t shard, size_t length, uint8_t byte,
                         uint64_t sequence) {
        std::vector<uint8_t> key(length, byte);
        const uint8_t value = byte;
        Require(memtables[shard]->Put(key.data(), key.size(), &value, 1, sequence) ==
                    axiom::Memtable::PutResult::kInserted,
                "key-length fixture insert failed");
    };
    put(0, 5, 'z', 1);
    put(0, 2, 'a', 2);
    put(1, 65, 'a', 3);
    put(1, 3, 'z', 4);
    for (size_t workers : {size_t{1}, size_t{2}}) {
        axiom::FlushSortExecutor executor(workers);
        std::vector<size_t> maxima{999, 999, 999, 999};
        const auto measured = executor.BuildSortedSnapshots(memtables, &maxima);
        Require(maxima == std::vector<size_t>({5, 65, 0}),
                "per-shard maximum key lengths are not exact");
        const auto ordinary = executor.BuildSortedSnapshots(memtables);
        Require(ordinary.size() == measured.size(), "ordinary sort shape changed");
        for (size_t shard = 0; shard < measured.size(); ++shard) {
            Require(ordinary[shard].size() == measured[shard].size(),
                    "key-length collection changed snapshot population");
            for (size_t i = 0; i < measured[shard].size(); ++i)
                Require(ordinary[shard][i].hash() == measured[shard][i].hash() &&
                            ordinary[shard][i].sequence_number() ==
                                measured[shard][i].sequence_number(),
                        "key-length collection changed snapshot ordering/recency");
        }
        Require(executor.BuildSortedSnapshots({}, &maxima).empty() && maxima.empty(),
                "empty snapshot batch did not clear key-length outputs");
    }
}

}  // namespace

int main() {
    // A broken application/executor join must fail boundedly, including during
    // destructor cleanup. Individual rendezvous also have diagnostic deadlines.
    ::alarm(30);
    try {
        CheckRendezvous();
        CheckConcurrentCallers();
        CheckErrorsJoin();
        CheckAdmissionRollback();
        CheckInlineAndValidation();
        CheckSnapshotKeyLengths();
    } catch (const std::exception& error) {
        std::cerr << "flush coordinated executor failed: " << error.what() << '\n';
        return 1;
    } catch (...) {
        std::cerr << "flush coordinated executor failed with unexpected exception\n";
        return 1;
    }
    std::cout << "flush coordinated executor ownership/rollback tests passed\n";
    return 0;
}
