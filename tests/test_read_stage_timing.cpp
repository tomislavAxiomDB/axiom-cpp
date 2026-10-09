#define AXIOM_READ_STAGE_TIMING 1
#include "read_stage_timing.h"
#include <future>
#include <iostream>
#include <stdexcept>

using namespace axiom::read_stage_timing;
namespace {
Stamp fake{};
size_t clock_calls = 0;
Stamp FakeClock() noexcept { ++clock_calls; return fake; }
void Advance(uint64_t wall, uint64_t cpu) { fake = {wall, cpu}; }
void Check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
Cell Sum(const Result& result) {
    Cell total;
    for (const auto& group : result.cells) for (const auto& cell : group) total.Merge(cell);
    return total;
}
}
int main(int argc, char** argv) {
    try {
        {
            Recorder disabled(false, FakeClock);
            { Scope ignored(Stage::ReadSubmission); }
            disabled.Stop(); Check(clock_calls == 0 && active == nullptr, "disabled recorder reads a clock");
        }
        Recorder record(true, FakeClock);
        Advance(10, 2);
        {
            Scope scan(Group::OrderLineScan, Stage::Caller);
            Advance(20, 4);
            {
                Scope read(Stage::ReadCompletionWait);
                struct Request { size_t len; } requests[]{{4096}, {4096}};
                AXIOM_READ_STAGE_BATCH_ISSUED(requests, 2, true);
                Advance(30, 6);
                try {
                    Scope prepare(Stage::ScanMemoryViews);
                    Advance(70, 30);
                    throw std::runtime_error("deliberate callback failure");
                } catch (const std::runtime_error&) {}
                Check(active->stage() == Stage::ReadCompletionWait, "exception did not restore outer read stage");
                Advance(90, 32);
            }
            Advance(100, 35);
        }
        Advance(110, 36); record.Stop();
        const auto& r = record.result();
        const auto& scan = r.cells[size_t(Group::OrderLineScan)];
        Check(r.attempts == 1 && r.wall_ns == 110 && r.cpu_ns == 36, "record endpoints differ");
        Check(scan[size_t(Stage::ReadCompletionWait)].wall_ns == 30, "overlapped preparation double-counted as read wait");
        Check(scan[size_t(Stage::ScanMemoryViews)].wall_ns == 40, "preparation elapsed time lost");
        Check(scan[size_t(Stage::Caller)].wall_ns == 20, "caller scan elapsed time lost");
        Check(r.native_batch_waves[size_t(Group::OrderLineScan)] == 1 &&
              r.native_batch_requests[size_t(Group::OrderLineScan)] == 2 &&
              r.native_batch_bytes[size_t(Group::OrderLineScan)] == 8192,
              "native submitted wave accounting differs");
        Check(Sum(r).wall_ns == r.wall_ns && Sum(r).cpu_ns == r.cpu_ns, "exclusive accounting does not partition time");
        Check(active == nullptr, "thread-local recorder remains installed");
        const auto child = std::async(std::launch::async, [] {
            Check(active == nullptr, "another thread inherited recorder");
            Recorder thread_record(true); { Scope scope(Group::StockPoints, Stage::RoutingAndLeases); }
            thread_record.Stop();
            return thread_record.result();
        }).get();
        Check(child.attempts == 1 && Sum(child).wall_ns == child.wall_ns && Sum(child).cpu_ns == child.cpu_ns,
              "real clock/thread accounting failed");
        Result merged; merged.Merge(r); merged.Merge(child);
        Check(merged.attempts == 2 && Sum(merged).wall_ns == merged.wall_ns, "caller merge lost elapsed time");
        std::cout << "PASS: nested overlap, exception restoration, disabled clock, thread isolation, merge, exact wall/CPU partition\n";
        if (argc > 1) {
            const auto samples = std::stoull(argv[1]); Check(samples > 0, "clock calibration sample count is zero");
            const auto begin = Now(); Stamp observed{};
            for (uint64_t i = 0; i < samples; ++i) observed = Now();
            const auto end = Now();
            std::cout << "clock_pair_samples=" << samples << " mean_ns="
                      << double(end.wall - begin.wall) / samples
                      << " observed_cpu_ns=" << observed.cpu << '\n';
        }
        return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
