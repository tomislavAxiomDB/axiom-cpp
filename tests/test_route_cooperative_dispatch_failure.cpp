#include "compaction_route_pipeline.h"
#include "io_retry.h"

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <iostream>
#include <mutex>
#include <new>
#include <stdexcept>
#include <thread>
#include <utility>

namespace {
using namespace axiom;
using namespace std::chrono_literals;

struct AllocationFault {
    unsigned target = 0, calls = 0;
    bool fired = false;
};
thread_local AllocationFault* allocation_fault = nullptr;
struct AllocationScope {
    explicit AllocationScope(AllocationFault& fault)
        : prior(std::exchange(allocation_fault, &fault)) {}
    ~AllocationScope() { allocation_fault = prior; }
    AllocationFault* prior;
};
void Require(bool good, const char* message) {
    if (!good) throw std::runtime_error(message);
}
template<class Predicate> bool WaitFor(Predicate predicate) {
    const auto deadline = std::chrono::steady_clock::now() + 10s;
    while (!predicate()) {
        if (std::chrono::steady_clock::now() >= deadline) return false;
        std::this_thread::sleep_for(1ms);
    }
    return true;
}

// Actual parent-owned scratch and its existing route-memory reservation.
// No map mutation takes place here, so this fixture acquires no map debt.
struct Scratch {
    static constexpr size_t kWords = 64;
    static constexpr uint64_t kBytes = kWords * sizeof(uint64_t);
    static constexpr uint64_t kValue = UINT64_C(0x51a7c0ffee);
    CompactionRoutePipeline& pipeline;
    std::atomic<bool>& live;
    std::array<uint64_t, kWords> words{};
    Scratch(CompactionRoutePipeline& route, std::atomic<bool>& present)
        : pipeline(route), live(present) {
        words.fill(kValue);
        pipeline.AccountRouteMemory(kBytes, 0, 0);
        live.store(true);
    }
    ~Scratch() {
        words.fill(0);
        live.store(false);
        pipeline.ReleaseRouteMemory(kBytes, 0, 0);
    }
};

void DispatchFailure(bool queue_failure, bool owned) {
    Require(owned || !queue_failure, "ownerless fixture must have no retained retry");
    IoRetryContext owner, ambient, independent;
    IoRetryJob job(owner);
    constexpr size_t tasks = 128; // fixture only; forces real deque growth
    std::array<std::atomic<unsigned>, tasks> visits{};
    std::atomic<unsigned> started{0}, ended{0}, notifications{0};
    std::atomic<bool> saw_retry{false}, held{false}, parent_returned{false};
    std::atomic<bool> wrong_owner{false}, wrong_error{false}, bad_bytes{false};
    std::atomic<bool> scratch_live{false}, unexpected_success{false};
    std::mutex mutex;
    std::condition_variable changed;
    bool release = false;
    AllocationFault fault{queue_failure ? 2u : 1u};

    // This existing hook runs AFTER accepted enqueue unlocks both mutexes.
    // Rendezvous before the next allocation, never while holding queue_mutex_.
    // The other dedicated worker therefore enters its real environmental wait
    // before allocation refusal. No worker-count or scheduling change is used.
    CompactionRoutePipeline pipeline(2, [&]() noexcept {
        if (notifications.fetch_add(1) == 0 && queue_failure)
            saw_retry.store(WaitFor([&] { return owner.retrying_requests() != 0; }));
    });
    CompactionRoutePipeline::BatchHandle parent;
    {
        IoRetryScope scope(owned ? &owner : nullptr, owned ? &job : nullptr);
        parent = pipeline.CreateBatch();
    }
    struct Drain {
        IoRetryContext& owner;
        IoRetryContext& ambient;
        CompactionRoutePipeline& pipeline;
        const CompactionRoutePipeline::BatchHandle& parent;
        std::mutex& mutex;
        std::condition_variable& changed;
        bool& release;
        bool joined = false;
        ~Drain() {
            if (joined) return;
            // Failure-only teardown wakes either context even against the old
            // implementation, then joins before fixture storage can disappear.
            owner.BeginFailure(EIO);
            ambient.BeginFailure(EIO);
            { std::lock_guard<std::mutex> lock(mutex); release = true; }
            changed.notify_all();
            try { pipeline.Wait(parent); } catch (...) {}
        }
    } drain{owner, ambient, pipeline, parent, mutex, changed, release};

    // Submit under an unrelated context as well as installing one inside the
    // callback. Both accepted parent and children must keep the captured owner.
    {
        IoRetryScope submit_scope(&ambient);
        pipeline.Submit(parent, [&] {
            struct Returned {
                std::atomic<bool>& flag;
                ~Returned() { flag.store(true); }
            } returned{parent_returned};
            Scratch scratch(pipeline, scratch_live);
            if (current_io_retry_context != (owned ? &owner : nullptr) ||
                current_io_retry_job != (owned ? &job : nullptr))
                wrong_owner.store(true);
            IoRetryScope decoy(&ambient);
            const auto body = [&](size_t ordinal) {
                visits[ordinal].fetch_add(1);
                started.fetch_add(1);
                if (current_io_retry_context != &owner || current_io_retry_job != &job)
                    wrong_owner.store(true);
                if (queue_failure) {
                    auto* context = current_io_retry_context;
                    if (!context) wrong_owner.store(true);
                    else {
                        try {
                            context->Wait(EIO, 1h, current_io_retry_job);
                            wrong_error.store(true);
                        } catch (const IoShutdownError& error) {
                            if (error.code().value() != ENOMEM) wrong_error.store(true);
                        }
                    }
                    if (ordinal == 0) {
                        std::unique_lock<std::mutex> lock(mutex);
                        held.store(true);
                        changed.notify_all();
                        changed.wait(lock, [&] { return release; });
                    }
                }
                if (!scratch_live.load() || scratch.words[ordinal % Scratch::kWords] != Scratch::kValue)
                    bad_bytes.store(true);
                ended.fetch_add(1);
            };
            // Construct this borrowed-pointer function before arming. The first
            // observed allocation is the child batch, the second deque growth.
            // Accepted-prefix assertions reject any different allocation shape.
            const std::function<void(size_t)> task = [&body](size_t ordinal) { body(ordinal); };
            try {
                AllocationScope inject(fault);
                pipeline.RunCooperatively(tasks, task);
                unexpected_success.store(true);
            } catch (...) {
                if (current_io_retry_context != &ambient || current_io_retry_job != nullptr)
                    wrong_owner.store(true);
                throw;
            }
        });
    }

    Require(WaitFor([&] { return queue_failure ? held.load() : parent_returned.load(); }),
            "dispatch refusal did not wake its retained child before join");
    if (queue_failure) {
        Require(WaitFor([&] {
            const auto stats = pipeline.GetStats();
            return stats.submitted >= 2 && stats.completed + 2 == stats.submitted;
        }), "accepted children other than the held borrower did not drain");
        const auto memory = pipeline.GetRouteMemoryStats();
        const auto stats = pipeline.GetStats();
        Require(saw_retry.load() && owner.error() == ENOMEM && owner.closing(),
                "original dispatch errno was not published before retained retry drained");
        Require(!parent_returned.load() && scratch_live.load() &&
                memory.scratch_reserved_live_bytes == Scratch::kBytes &&
                memory.gate_reserved_live_bytes == Scratch::kBytes &&
                memory.map_debt_reserved_live_bytes == 0 &&
                memory.map_transient_reserved_live_bytes == 0,
                "parent returned its borrowed scratch or credit before the genuine join");
        Require(stats.active == 2 && pipeline.pending_tasks() == 2 &&
                started.load() == ended.load() + 1 && started.load() == stats.submitted - 1,
                "held child or rejected enqueue changed pending ownership");
    }
    { std::lock_guard<std::mutex> lock(mutex); release = true; }
    changed.notify_all();
    int result = 0;
    try { pipeline.Wait(parent); }
    catch (const IoShutdownError& error) { result = error.code().value(); }
    catch (...) { result = -1; }
    drain.joined = true;

    Require(fault.fired && fault.calls == fault.target && result == ENOMEM &&
            !unexpected_success.load(), "actual allocation refusal lost its typed cause");
    Require(owned ? owner.error() == ENOMEM && owner.closing()
                  : owner.error() == 0 && !owner.closing(),
            "captured owner was not preserved, including ownerless dispatch");
    Require(!ambient.error() && !ambient.closing() && !wrong_owner.load(),
            "dispatch adopted an unrelated ambient owner or lost captured job");
    Require(!wrong_error.load() && owner.retrying_requests() == 0 &&
            ambient.retrying_requests() == 0 && !bad_bytes.load(),
            "retained child lost cause, bytes, or joined lifetime");
    const unsigned count = started.load();
    Require(queue_failure ? count > 0 && count < tasks : count == 0,
            "allocation fault missed the required accepted-prefix boundary");
    Require(count == ended.load() && notifications.load() == count,
            "accepted prefix did not finish exactly once");
    for (size_t i = 0; i < tasks; ++i)
        Require(visits[i].load() == (i < count ? 1u : 0u),
                "accepted ordinal was lost/repeated or rejected suffix ran");
    const auto stats = pipeline.GetStats();
    const auto memory = pipeline.GetRouteMemoryStats();
    Require(parent_returned.load() && !scratch_live.load() && stats.active == 0 &&
            stats.submitted == count + 1 && stats.completed == stats.submitted &&
            stats.helper_active == 0 && pipeline.pending_tasks() == 0 &&
            memory.gate_reserved_live_bytes == 0,
            "dispatch returned with live work, scratch, or credits");

    CompactionRoutePipeline::BatchHandle other;
    { IoRetryScope scope(&independent); other = pipeline.CreateBatch(); }
    std::atomic<bool> independent_ran{false};
    {
        IoRetryScope decoy(&ambient);
        pipeline.Submit(other, [&] {
            independent_ran.store(current_io_retry_context == &independent &&
                                  current_io_retry_job == nullptr);
        });
    }
    pipeline.Wait(other);
    Require(independent_ran.load() && !independent.error() && !independent.closing(),
            "failed owner stopped independent route work or leaked worker scope");
}

void TaskFailureIsDistinct(bool allocation_error) {
    IoRetryContext owner;
    CompactionRoutePipeline pipeline(2);
    CompactionRoutePipeline::BatchHandle parent;
    { IoRetryScope scope(&owner); parent = pipeline.CreateBatch(); }
    std::atomic<unsigned> completed{0};
    pipeline.Submit(parent, [&] {
        pipeline.RunCooperatively(16, [&](size_t ordinal) {
            completed.fetch_add(1);
            if (ordinal == 0) {
                if (allocation_error) throw std::bad_alloc();
                throw std::runtime_error("ordinary child failure");
            }
        });
    });
    bool caught = false;
    try { pipeline.Wait(parent); }
    catch (const IoShutdownError&) {}
    catch (const std::bad_alloc&) { caught = allocation_error; }
    catch (const std::runtime_error&) { caught = !allocation_error; }
    Require(caught && completed.load() == 16 && !owner.error() && !owner.closing() &&
            pipeline.pending_tasks() == 0,
            "ordinary child exception was relabeled as dispatch allocation failure");
}

void WrongWorkerIsDistinct() {
    IoRetryContext owner;
    CompactionRoutePipeline pipeline(2), foreign(2);
    IoRetryScope scope(&owner);
    unsigned rejected = 0;
    try { pipeline.RunCooperatively(2, [](size_t) {}); }
    catch (const std::logic_error&) { ++rejected; }
    const auto parent = pipeline.CreateBatch();
    pipeline.Submit(parent, [&] {
        try { foreign.RunCooperatively(2, [](size_t) {}); }
        catch (const std::logic_error&) { ++rejected; }
    });
    pipeline.Wait(parent);
    Require(rejected == 2 && !owner.error() && !owner.closing(),
            "non-worker or foreign-pipeline contract changed");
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

int main() {
    try {
        DispatchFailure(false, true);
        DispatchFailure(true, true);
        DispatchFailure(false, false);
        TaskFailureIsDistinct(false);
        TaskFailureIsDistinct(true);
        WrongWorkerIsDistinct();
        std::cout << "PASS cooperative dispatch: captured owner before accepted drain, exact scratch/credits and independent work\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << '\n';
        return 1;
    }
}
