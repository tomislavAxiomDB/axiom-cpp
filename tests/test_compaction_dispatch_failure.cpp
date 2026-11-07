#include "compaction_executor.h"
#include "io_retry.h"

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <iostream>
#include <mutex>
#include <new>
#include <stdexcept>
#include <thread>

namespace {
using namespace axiom;
using namespace std::chrono_literals;
struct AllocationFault {
    unsigned target = 0, calls = 0;
    bool fired = false;
};
thread_local AllocationFault* allocation_fault = nullptr;
struct AllocationScope {
    explicit AllocationScope(AllocationFault& fault) { allocation_fault = &fault; }
    ~AllocationScope() { allocation_fault = nullptr; }
};
void Require(bool good, const char* message) {
    if (!good) throw std::runtime_error(message);
}
template<class Predicate> bool Wait(Predicate predicate) {
    const auto deadline = std::chrono::steady_clock::now() + 10s;
    while (!predicate()) {
        if (std::chrono::steady_clock::now() >= deadline) return false;
        std::this_thread::sleep_for(1ms);
    }
    return true;
}
enum class Fault { kBatch, kQueue, kGatedQueue, kGate };

void Case(Fault kind) {
    IoRetryContext owner, independent;
    IoRetryJob job(owner);
    CompactionExecutor executor(2);
    constexpr size_t tasks = 128; // bounded fixture; forces real deque growth
    std::array<std::atomic<unsigned>, tasks> visits{};
    std::atomic<unsigned> started{0}, ended{0}, callbacks{0};
    std::atomic<bool> callback_saw_retry{false}, held{false}, returned{false};
    std::atomic<bool> wrong_error{false}, independent_ran{false};
    std::mutex mutex;
    std::condition_variable changed;
    bool release = false;
    int result = 0;
    const bool empty = kind == Fault::kBatch;
    const int expected_error = kind == Fault::kGate ? EACCES : ENOMEM;
    // Batch allocation is first. The function objects are constructed before
    // arming, and their small captures need no allocation when copied. The
    // second observed new is real deque growth; assertions below require a
    // nonempty accepted prefix rather than assuming a particular node size.
    AllocationFault fault{empty ? 1u : kind == Fault::kGate ? 0u : 2u};
    const auto task_body = [&](size_t ordinal) {
        IoRetryScope scope(&owner, &job);
        visits[ordinal].fetch_add(1);
        started.fetch_add(1);
        try { owner.Wait(EIO, 1h, &job); wrong_error.store(true); }
        catch (const IoShutdownError& error) {
            if (error.code().value() != expected_error) wrong_error.store(true);
        }
        if (ordinal == 0) {
            std::unique_lock<std::mutex> lock(mutex);
            held.store(true); changed.notify_all();
            changed.wait(lock, [&] { return release; });
        }
        ended.fetch_add(1);
    };
    // Copying the task into Batch copies this single borrowed pointer, not
    // the larger fixture capture. It lives through the mandatory join.
    const std::function<void(size_t)> task = [&task_body](size_t ordinal) { task_body(ordinal); };
    const CompactionExecutor::DispatchGate gate = [&](size_t, size_t, size_t) {
        if (kind == Fault::kGate) {
            if (!Wait([&] { return owner.retrying_requests() != 0; }))
                throw std::runtime_error("first accepted range did not retain its retry");
            throw std::system_error(EACCES, std::system_category(), "dispatch gate");
        }
        return true;
    };
    const std::function<void(std::exception_ptr)> failure = [&](std::exception_ptr error) {
        callbacks.fetch_add(1);
        if (!empty) callback_saw_retry.store(Wait([&] { return owner.retrying_requests() != 0; }));
        try { std::rethrow_exception(error); }
        catch (const std::bad_alloc&) { FailIoTerminal(ENOMEM, "dispatch-allocation", &owner); }
        catch (const std::system_error& original) {
            FailIoTerminal(original.code().value(), "dispatch-gate", &owner);
        }
    };
    std::thread coordinator([&] {
        IoRetryScope scope(&owner, &job);
        try {
            AllocationScope inject(fault);
#ifdef AXIOM_TEST_OLD_EXECUTOR
            if (kind == Fault::kGatedQueue || kind == Fault::kGate)
                executor.RunGated(tasks, task, CompactionExecutor::WorkClass::kRequired, gate);
            else executor.Run(tasks, task, CompactionExecutor::WorkClass::kRequired);
#else
            if (kind == Fault::kGatedQueue || kind == Fault::kGate)
                executor.RunGated(tasks, task, CompactionExecutor::WorkClass::kRequired, gate, failure);
            else executor.Run(tasks, task, CompactionExecutor::WorkClass::kRequired, failure);
#endif
        } catch (const IoShutdownError& error) { result = error.code().value(); }
        catch (...) { result = -1; }
        returned.store(true);
    });
    struct Cleanup {
        IoRetryContext& owner;
        std::mutex& mutex;
        std::condition_variable& changed;
        bool& release;
        std::thread& coordinator;
        ~Cleanup() {
            owner.BeginFailure(EIO);
            { std::lock_guard<std::mutex> lock(mutex); release = true; }
            changed.notify_all();
            if (coordinator.joinable()) coordinator.join();
        }
    } cleanup{owner, mutex, changed, release, coordinator};
    const bool reached = Wait([&] { return empty ? returned.load() : held.load(); });
    const bool joined_after_hold = reached && (empty || !returned.load());
    // A failed owner never shuts down the shared executor. While its first
    // accepted task is still held, a separate owner can use the other lane.
    if (reached) {
        IoRetryScope scope(&independent);
        executor.Run(1, [&](size_t) { independent_ran.store(true); });
    }
    { std::lock_guard<std::mutex> lock(mutex); release = true; }
    changed.notify_all();
    if (!Wait([&] { return returned.load(); })) owner.BeginFailure(EIO);
    coordinator.join();
    Require(reached, "dispatch failure did not signal retained work before join");
    Require(joined_after_hold, "dispatch failure escaped before accepted cleanup");
    Require(callbacks.load() == 1 && result == expected_error && owner.error() == expected_error,
            "dispatch error callback lost original cause or ran more than once");
    Require(kind == Fault::kGate || fault.fired, "actual allocation refusal did not fire");
    Require(!wrong_error.load() && owner.retrying_requests() == 0,
            "retained retry lost initiating error or outlived return");
    Require(empty ? started.load() == 0 : started.load() > 0 && started.load() < tasks && callback_saw_retry.load(),
            "fault did not reach the required accepted-prefix boundary");
    Require(started.load() == ended.load(), "accepted task did not finish exactly once");
    for (size_t i = 0; i < tasks; ++i)
        Require(visits[i].load() == (i < started.load() ? 1u : 0u), "accepted prefix was skipped or repeated");
    const auto stats = executor.GetStats();
    Require(stats.active_workers == 0 && stats.queued_tasks == 0 && stats.optional_workers == 0,
            "executor retained accepted ownership after error");
    Require(independent_ran.load() && !independent.error() && !independent.closing(),
            "failed owner affected independent executor work");
}

void TaskFailureIsDistinct() {
    CompactionExecutor executor(2);
    unsigned callbacks = 0;
    std::atomic<unsigned> completed{0};
    bool caught = false;
    try {
        executor.Run(4, [&](size_t ordinal) {
            completed.fetch_add(1);
            if (ordinal == 0) throw std::runtime_error("task failure");
        }, CompactionExecutor::WorkClass::kRequired
#ifndef AXIOM_TEST_OLD_EXECUTOR
        ,
        [&](std::exception_ptr) { ++callbacks; }
#endif
        );
    } catch (const std::runtime_error&) { caught = true; }
    Require(caught && !callbacks && completed.load() == 4,
            "task failure was treated as an admission failure");
}
} // namespace

extern "C" void* __real__Znwm(size_t);
extern "C" void* __wrap__Znwm(size_t bytes) {
    if (allocation_fault && allocation_fault->target && !allocation_fault->fired &&
        ++allocation_fault->calls == allocation_fault->target) {
        allocation_fault->fired = true;
        throw std::bad_alloc();
    }
    return __real__Znwm(bytes);
}
int main(int argc, char** argv) {
    try {
        if (argc == 2 && std::string(argv[1]) == "--queue") { Case(Fault::kQueue); return 0; }
        if (argc == 2 && std::string(argv[1]) == "--gate") { Case(Fault::kGate); return 0; }
        for (const auto fault : {Fault::kBatch, Fault::kQueue, Fault::kGatedQueue, Fault::kGate})
            Case(fault);
        TaskFailureIsDistinct();
        std::cout << "PASS dispatch failure signals before joined prefix, exact cause and independent work\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << '\n'; return 1;
    }
}
