#include "trl_map.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <future>
#include <iostream>
#include <mutex>
#include <thread>
#include <utility>

namespace {
using namespace std::chrono_literals;

struct Pause {
    std::mutex mutex;
    std::condition_variable changed;
    bool reached = false;
    bool released = false;

    void Enter() {
        std::unique_lock<std::mutex> lock(mutex);
        reached = true;
        changed.notify_all();
        changed.wait(lock, [&] { return released; });
    }
    bool Wait() {
        std::unique_lock<std::mutex> lock(mutex);
        return changed.wait_for(lock, 5s, [&] { return reached; });
    }
    void Release() {
        std::lock_guard<std::mutex> lock(mutex);
        released = true;
        changed.notify_all();
    }
};

// Link wrappers pause the real publication/admission boundaries. No engine
// hooks, scheduling changes, sleeps, or assumptions about thread dispatch.
thread_local Pause* before_grace = nullptr;
thread_local Pause* writer_wait = nullptr;

void Require(bool condition, const char* message) {
    if (condition) return;
    std::cerr << "writer admission: " << message << std::endl;
    // A failed dependency assertion can leave the intentionally blocked
    // workers mutually waiting. Fail the process rather than join the cycle.
    std::_Exit(1);
}

void AdmissionDoesNotRetainReader(bool published) {
    axiom::TRLMap::LevelConfig cfg;
    cfg.bitSpacePower = 20;
    cfg.lookaheadBits = 10;
    cfg.valueBits = 1;
    cfg.valueMin = 0;
    cfg.valueMax = 1;
    axiom::TRLMap map(std::vector<axiom::TRLMap::LevelConfig>{cfg});
    map.SetInsertDeltaCap(0);

    // A real shared sweep forces the legal encoding-only birth. Its writer
    // gate must remain closed until the prior layout's readers have left.
    auto sweep = map.AcquireSweepWidthFreeze();
    Pause publication, admission;
    auto birth = std::async(std::launch::async, [&] {
        before_grace = &publication;
        return map.BirthEmptyLevel(0, 20, 11);
    });
    Require(publication.Wait(), "birth did not reach its RCU grace period");

    constexpr uint64_t hash = UINT64_C(0x8420000000000000);
    auto writer = std::async(std::launch::async, [&] {
        auto freeze = map.AcquireSweepWidthFreeze();
        writer_wait = &admission;
        uint64_t input = hash;
        if (published)
            map.PutPublishedHashBatchWidthFrozen(
                &input, nullptr, 1, 1, 0, false, nullptr);
        else
            map.PutHashBatch(&input, 1, 0);
    });
    Require(admission.Wait(), "writer did not wait for closed admission");
    publication.Release();

    // Keep the waiting writer deliberately stopped. Publication must finish
    // independently; otherwise its grace period is waiting for that writer's
    // RCU section, while the writer waits for publication to reopen its gate.
    Require(birth.wait_for(5s) == std::future_status::ready,
            "writer admission retained an RCU reader and deadlocked publication");
    Require(birth.get() == axiom::TRLMap::EmptyLevelBirth::kEncodingOnly,
            "did not exercise the shared-freeze encoding-only birth");
    Require(writer.wait_for(0s) != std::future_status::ready,
            "writer bypassed the deliberately held admission boundary");
    admission.Release();
    Require(writer.wait_for(5s) == std::future_status::ready,
            "writer did not resume after publication");
    writer.get();

    const auto values = map.GetByHash(hash);
    Require(std::find(values.begin(), values.end(), 0) != values.end(),
            "admitted insertion lost its route");
    // Differ only in the new eleventh lookahead bit. A stale pre-admission
    // snapshot would encode too few bits even if the deadlock were removed.
    const auto negative = map.GetByHash(hash ^ (UINT64_C(1) << (64 - 31)));
    Require(std::find(negative.begin(), negative.end(), 0) == negative.end(),
            "admitted insertion used the old routing width");
    Require(map.GetLevelPackedEntryCount(0) == 1,
            "admitted insertion changed the live route count");
}
}  // namespace

extern "C" void __real_urcu_memb_synchronize_rcu();
extern "C" void __wrap_urcu_memb_synchronize_rcu() {
    if (auto* pause = std::exchange(before_grace, nullptr)) pause->Enter();
    __real_urcu_memb_synchronize_rcu();
}
extern "C" int __real_sched_yield();
extern "C" int __wrap_sched_yield() {
    if (auto* pause = std::exchange(writer_wait, nullptr)) pause->Enter();
    return __real_sched_yield();
}

int main() {
    AdmissionDoesNotRetainReader(false);
    AdmissionDoesNotRetainReader(true);
    std::cout << "writer admission: publication progresses and fresh-width routes survive\n";
}
