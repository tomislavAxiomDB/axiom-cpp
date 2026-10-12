#pragma once
// Diagnostic-only elapsed attribution. Ordinary builds emit no timing code.
// Exclusive stage/group accounting partitions one caller's transaction; CPU
// preparation nested inside an outstanding read is charged to preparation,
// never again to the outer I/O interval. These are observed times, not a claim
// that device service stops while the caller prepares its next window.
#if defined(AXIOM_READ_STAGE_TIMING) && AXIOM_READ_STAGE_TIMING
#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <ctime>

namespace axiom::read_stage_timing {
enum class Group : size_t { Lifecycle, District, CallerSetup, OrderLineScan, StockPoints, Count };
enum class Stage : size_t {
    Caller, TransactionFinish, ApiSetup, KeyEncoding, MemoryLookup,
    RoutingAndLeases, PointPlanning, PointDecode, ValueValidation,
    ScanLeases, ScanPagePlanning, ScanPositionAndMerge, ScanMemoryViews, PageCacheAndDescriptors,
    RawExtentMapping, ReadSubmission, ReadCompletionWait, Count
};
inline constexpr size_t kGroups = static_cast<size_t>(Group::Count);
inline constexpr size_t kStages = static_cast<size_t>(Stage::Count);
inline constexpr const char* group_names[kGroups] = {
    "transaction-lifecycle", "district-point", "caller-setup", "order-line-scan", "stock-point-batch"
};
inline constexpr const char* stage_names[kStages] = {
    "caller-work", "transaction-finish", "api-setup", "family-key-encoding",
    "memory-point-lookup", "routing-and-physical-leases", "point-page-planning",
    "point-record-decode", "value-validation", "scan-source-leases", "scan-page-planning", "scan-position-decode-merge",
    "scan-memory-ordered-views", "page-cache-and-descriptors", "raw-extent-mapping",
    "read-submission", "read-completion-wait"
};
struct Stamp { uint64_t wall = 0, cpu = 0; };
inline Stamp Now() noexcept {
    timespec wall{}, cpu{};
    const int wall_result = ::clock_gettime(CLOCK_MONOTONIC, &wall);
    const int cpu_result = ::clock_gettime(CLOCK_THREAD_CPUTIME_ID, &cpu);
    assert(wall_result == 0 && cpu_result == 0);
    (void)wall_result; (void)cpu_result;
    return {uint64_t(wall.tv_sec) * 1000000000ULL + uint64_t(wall.tv_nsec),
            uint64_t(cpu.tv_sec) * 1000000000ULL + uint64_t(cpu.tv_nsec)};
}
struct Cell {
    uint64_t wall_ns = 0, cpu_ns = 0, entries = 0;
    void Merge(const Cell& value) noexcept {
        wall_ns += value.wall_ns; cpu_ns += value.cpu_ns; entries += value.entries;
    }
};
struct Result {
    std::array<std::array<Cell, kStages>, kGroups> cells{};
    std::array<uint64_t, kGroups> native_batch_waves{}, native_batch_requests{}, native_batch_bytes{}, fallback_batch_requests{};
    std::array<uint64_t, kGroups> scan_calls{}, scan_single_row_calls{}, scan_runs{};
    uint64_t attempts = 0, wall_ns = 0, cpu_ns = 0, transitions = 0;
    void Merge(const Result& value) noexcept {
        attempts += value.attempts; wall_ns += value.wall_ns; cpu_ns += value.cpu_ns;
        transitions += value.transitions;
        for (size_t g = 0; g < kGroups; ++g) {
            for (size_t s = 0; s < kStages; ++s) cells[g][s].Merge(value.cells[g][s]);
            native_batch_waves[g] += value.native_batch_waves[g];
            native_batch_requests[g] += value.native_batch_requests[g];
            native_batch_bytes[g] += value.native_batch_bytes[g];
            fallback_batch_requests[g] += value.fallback_batch_requests[g];
            scan_calls[g] += value.scan_calls[g]; scan_single_row_calls[g] += value.scan_single_row_calls[g];
            scan_runs[g] += value.scan_runs[g];
        }
    }
};
class Recorder;
inline thread_local Recorder* active = nullptr;
class Recorder {
public:
    using Clock = Stamp (*)() noexcept;
    explicit Recorder(bool enabled, Clock clock = Now) noexcept
        : previous_(active), enabled_(enabled), clock_(clock) {
        if (!enabled_) return;
        assert(active == nullptr);
        result_.attempts = 1; begin_ = last_ = clock_(); active = this;
        result_.cells[size_t(group_)][size_t(stage_)].entries = 1;
    }
    ~Recorder() { Stop(); }
    void Stop() noexcept {
        if (!enabled_) return;
        const auto end = clock_(); Flush(end);
        result_.wall_ns = end.wall - begin_.wall; result_.cpu_ns = end.cpu - begin_.cpu;
        active = previous_; enabled_ = false;
    }
    const Result& result() const noexcept { return result_; }
    Group group() const noexcept { return group_; }
    Stage stage() const noexcept { return stage_; }
    template<class Request> void BatchIssued(const Request* requests, size_t count, bool ring) noexcept {
        if (!count) return;
        const auto group = size_t(group_); ++result_.native_batch_waves[group];
        result_.native_batch_requests[group] += count;
        if (!ring) result_.fallback_batch_requests[group] += count;
        for (size_t i = 0; i < count; ++i) result_.native_batch_bytes[group] += requests[i].len;
    }
    void ScanCall(size_t limit) noexcept {
        ++result_.scan_calls[size_t(group_)];
        if (limit == 1) ++result_.scan_single_row_calls[size_t(group_)];
    }
    void ScanRuns(size_t count) noexcept { result_.scan_runs[size_t(group_)] += count; }
    void Select(Group group, Stage stage) noexcept {
        Flush(clock_()); group_ = group; stage_ = stage;
        ++result_.cells[size_t(group_)][size_t(stage_)].entries; ++result_.transitions;
    }
private:
    void Flush(Stamp next) noexcept {
        assert(next.wall >= last_.wall && next.cpu >= last_.cpu);
        auto& cell = result_.cells[size_t(group_)][size_t(stage_)];
        cell.wall_ns += next.wall - last_.wall; cell.cpu_ns += next.cpu - last_.cpu;
        last_ = next;
    }
    Recorder* previous_;
    bool enabled_;
    Clock clock_;
    Group group_ = Group::Lifecycle;
    Stage stage_ = Stage::Caller;
    Stamp begin_{}, last_{};
    Result result_{};
};
class Scope {
public:
    explicit Scope(Stage stage) noexcept : recorder_(active) {
        if (recorder_) Enter(recorder_->group(), stage);
    }
    Scope(Group group, Stage stage) noexcept : recorder_(active) {
        if (recorder_) Enter(group, stage);
    }
    ~Scope() { if (recorder_) recorder_->Select(previous_group_, previous_stage_); }
    void Switch(Stage stage) noexcept { if (recorder_) recorder_->Select(recorder_->group(), stage); }
    void Switch(Group group, Stage stage) noexcept { if (recorder_) recorder_->Select(group, stage); }
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;
private:
    void Enter(Group group, Stage stage) noexcept {
        previous_group_ = recorder_->group(); previous_stage_ = recorder_->stage();
        recorder_->Select(group, stage);
    }
    Recorder* recorder_;
    Group previous_group_ = Group::Lifecycle;
    Stage previous_stage_ = Stage::Caller;
};
}
#define AXIOM_READ_STAGE_SCOPE(name, stage) \
    ::axiom::read_stage_timing::Scope name(::axiom::read_stage_timing::Stage::stage)
#define AXIOM_READ_STAGE_GROUP(name, group, stage) \
    ::axiom::read_stage_timing::Scope name(::axiom::read_stage_timing::Group::group, ::axiom::read_stage_timing::Stage::stage)
#define AXIOM_READ_STAGE_SWITCH(name, stage) \
    name.Switch(::axiom::read_stage_timing::Stage::stage)
#define AXIOM_READ_STAGE_GROUP_SWITCH(name, group, stage) \
    name.Switch(::axiom::read_stage_timing::Group::group, ::axiom::read_stage_timing::Stage::stage)
#define AXIOM_READ_STAGE_BATCH_ISSUED(requests, count, ring) \
    do { if (::axiom::read_stage_timing::active) ::axiom::read_stage_timing::active->BatchIssued(requests, count, ring); } while (false)
#define AXIOM_READ_STAGE_SCAN_CALL(limit) \
    do { if (::axiom::read_stage_timing::active) ::axiom::read_stage_timing::active->ScanCall(limit); } while (false)
#define AXIOM_READ_STAGE_SCAN_RUNS(count) \
    do { if (::axiom::read_stage_timing::active) ::axiom::read_stage_timing::active->ScanRuns(count); } while (false)
#else
#define AXIOM_READ_STAGE_SCOPE(name, stage) ((void)0)
#define AXIOM_READ_STAGE_GROUP(name, group, stage) ((void)0)
#define AXIOM_READ_STAGE_SWITCH(name, stage) ((void)0)
#define AXIOM_READ_STAGE_GROUP_SWITCH(name, group, stage) ((void)0)
#define AXIOM_READ_STAGE_BATCH_ISSUED(requests, count, ring) ((void)0)
#define AXIOM_READ_STAGE_SCAN_CALL(limit) ((void)0)
#define AXIOM_READ_STAGE_SCAN_RUNS(count) ((void)0)
#endif
