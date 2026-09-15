#include "memtable_budget.h"

#include <atomic>
#include <chrono>
#include <future>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <thread>

using Budget = axiom::MemtableBudgetController;

static void Require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

int main() {
    // Growth scales from the original caps, preserving charges of old tokens.
    Budget budget(768, 128, 64, 1024, 384, 1536);
    auto old_set = budget.Reserve(384);
    auto old_workspace = budget.ReserveWorkspace(256);
    auto grown_set = budget.Reserve(768);
    auto s = budget.GetSnapshot();
    Require(s.memtable_limit_bytes == 1536 && s.total_bytes == 2048 &&
                s.minimum_set_bytes == 256, "partitions did not scale together");
    Require(old_set.bytes() == 384 && old_workspace.bytes() == 256 &&
                grown_set.bytes() == 768 && s.reserved_bytes == 1152,
            "growth re-priced old generations or lost their charges");
    auto new_workspace = budget.ReserveWorkspace(256);
    Require(budget.GetSnapshot().workspace_reserved_bytes == 512,
            "grown workspace headroom was not available");
    grown_set.Reset();
    auto ceiling_set = budget.Reserve(std::numeric_limits<size_t>::max());
    s = budget.GetSnapshot();
    Require(s.adaptive_target_bytes == 1536 && s.adaptive_growth_count == 2 &&
                s.memtable_limit_bytes == 3072 && s.total_bytes == 4096,
            "growth did not stop at the target-derived ceiling");
    ceiling_set.Reset();
    auto small_set = budget.Reserve(384);
    s = budget.GetSnapshot();
    Require(s.total_bytes == 4096 && s.adaptive_growth_count == 2 &&
                old_set.bytes() == 384,
            "smaller target shrank limits under live memory");

    // Both admission classes may already be waiting when the target grows.
    // Growth must wake them without borrowing memtable retirement headroom.
    Budget full(512, 128, 64, 768, 256, 1024);
    auto a = full.Reserve(256);
    auto b = full.Reserve(256);
    auto c = full.Reserve(256);
    auto w = full.ReserveWorkspace(256);
    auto pending_mem = std::async(std::launch::async, [&] { return full.Reserve(256); });
    auto pending_work = std::async(std::launch::async, [&] {
        return full.ReserveWorkspace(256);
    });
    Require(pending_mem.wait_for(std::chrono::milliseconds(30)) ==
                std::future_status::timeout, "full memtable cap did not block");
    Require(pending_work.wait_for(std::chrono::milliseconds(30)) ==
                std::future_status::timeout, "full workspace cap did not block");
    auto growth = full.Reserve(512);
    Require(pending_mem.wait_for(std::chrono::seconds(1)) == std::future_status::ready &&
                pending_work.wait_for(std::chrono::seconds(1)) == std::future_status::ready,
            "growth did not wake both kinds of admission");
    auto admitted_mem = pending_mem.get();
    auto admitted_work = pending_work.get();
    s = full.GetSnapshot();
    Require(s.reserved_bytes == 1024 && s.workspace_reserved_bytes == 512 &&
                s.total_bytes == 1536 && s.minimum_set_bytes == 256,
            "concurrent admission exceeded scaled non-borrowing partitions");

    // Repeated fractional steps must not compound alignment/truncation loss.
    Budget fractional(960, 128, 64, 1280, 100, 1000);
    for (size_t target = 101; target <= 1000; ++target) {
        auto token = fractional.Reserve(target);
    }
    s = fractional.GetSnapshot();
    Require(s.memtable_limit_bytes == 9600 && s.total_bytes == 12800 &&
                s.minimum_set_bytes == 1280,
            "growth compounded rounding instead of using original allowances");

    // Memtable-only mode must not silently enable workspace admission.
    Budget mem_only(512, 128, 64, 0, 256, 1024);
    auto doubled = mem_only.Reserve(512);
    s = mem_only.GetSnapshot();
    Require(s.total_bytes == s.memtable_limit_bytes && s.total_bytes == 1024,
            "disabled workspace acquired an independent allowance");

    // A wide intermediate is valid; an unrepresentable derived ceiling is not.
    const size_t maximum = std::numeric_limits<size_t>::max();
    Budget wide(maximum / 4, 1, 1, 0, maximum / 4, maximum / 2);
    auto wide_token = wide.Reserve(maximum / 2);
    Require(wide.GetSnapshot().memtable_limit_bytes == maximum / 2,
            "representable wide scaling was truncated");
    bool overflow = false;
    try { Budget bad(maximum / 2 + 1, 1, 1, 0, 1, 3); }
    catch (const std::overflow_error&) { overflow = true; }
    Require(overflow, "impossible ceiling was not rejected at construction");
    bool invalid = false;
    try { Budget bad(512, 128, 64, 0, 256, 128); }
    catch (const std::invalid_argument&) { invalid = true; }
    Require(invalid, "ceiling below base was accepted");
    std::cout << "adaptive memtable budget: growth, old tokens, ceiling, wakeups, "
                 "rounding and overflow passed\n";
}
