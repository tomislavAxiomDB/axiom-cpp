#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <mutex>
#include <utility>

namespace axiom {

// Per-database feedback from physical scans to work that reduces their fan-out.
// Ready-request ordering alone cannot protect writes already inside the device
// from continuously replenished scans. Bound that replenishment by relative
// completed transfer work, separately for compaction reads and writes.
//
// For pressure p, scan completions add to lead; compaction completions subtract
// units/p, without banking unused service. Scans may replenish while
//
//                     p * lead <= observed outstanding compaction work.
//
// This is an allowance to pass unfinished work, not an occupancy/device-depth
// limit. First admissions consume no allowance: all existing producers may
// issue concurrently. Later completions count even if an older request remains
// unfinished. Keep the largest observed outstanding work until the pipeline
// drains: shrinking the allowance on completion would cancel the progress we
// just credited. Nothing here makes Gets or compaction wait for scan I/O.
// Existing buffers, executor and rings still bound outstanding work.
class ScanCompactionPressure {
public:
    enum Work : size_t { kRead, kWrite, kKinds };
    // The existing scan-policy observation interval; not an I/O delay or rate.
    static constexpr uint64_t kSampleNs = 200000000;
    struct Stats {
        double pressure = 0;
        uint64_t scans_outstanding = 0, waiters = 0, waits = 0, wait_ns = 0;
        std::array<uint64_t, kKinds> compaction_outstanding{};
        std::array<uint64_t, kKinds> allowance{};
        std::array<double, kKinds> scan_lead{};
    };

    class Scan {
    public:
        Scan() = default;
        Scan(const Scan&) = delete;
        Scan& operator=(const Scan&) = delete;
        Scan(Scan&& other) noexcept
            : owner_(std::exchange(other.owner_, nullptr)), units_(other.units_) {}
        Scan& operator=(Scan&& other) noexcept {
            if (this != &other) {
                Reset();
                owner_ = std::exchange(other.owner_, nullptr);
                units_ = other.units_;
            }
            return *this;
        }
        ~Scan() { Reset(); }
        void Reset() noexcept {
            if (auto* owner = std::exchange(owner_, nullptr))
                owner->CompleteScan(units_);
        }
    private:
        friend class ScanCompactionPressure;
        Scan(ScanCompactionPressure* owner, uint64_t units)
            : owner_(owner), units_(units) {}
        ScanCompactionPressure* owner_ = nullptr;
        uint64_t units_ = 0;
    };

    ~ScanCompactionPressure() {
        if (scans_outstanding_.load() != 0 || waiters_.load() != 0) std::abort();
        for (const auto& work : work_)
            if (work.outstanding.load() != 0) std::abort();
    }

    void SetPressure(double value) {
        std::lock_guard<std::mutex> lock(wait_mutex_);
        value = std::isfinite(value) ? std::clamp(value, 0.0, 1.0) : 0;
        pressure_.store(value);
        if (value == 0)
            for (auto& work : work_) work.lead.store(0);
        changed_.notify_all();
    }

    Scan AcquireScan(uint64_t units) {
        return AcquireScan(units, [] {});
    }

    template<class Refresh>
    Scan AcquireScan(uint64_t units, Refresh refresh) {
        if (units == 0) return {};
        scans_outstanding_.fetch_add(units);
        Scan scan(this, units);
        if (Fits()) return scan;
        const auto began = std::chrono::steady_clock::now();
        waits_.fetch_add(1, std::memory_order_relaxed);
        waiters_.fetch_add(1);
        struct Waiting {
            std::atomic<uint64_t>& count;
            ~Waiting() { count.fetch_sub(1); }
        } waiting{waiters_};
        std::unique_lock<std::mutex> lock(wait_mutex_);
        while (!Fits()) {
            if (changed_.wait_for(lock, std::chrono::nanoseconds(kSampleNs)) ==
                std::cv_status::timeout) {
                // A stalled write need not complete before a Get-heavy demand
                // switch changes pressure. No database lock is held while
                // sleeping, and observation never runs under this mutex.
                lock.unlock();
                refresh();
                lock.lock();
            }
        }
        wait_ns_.fetch_add(static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now() - began).count()),
            std::memory_order_relaxed);
        return scan;
    }

    void Begin(Work kind, uint64_t units) {
        if (units == 0) return;
        std::lock_guard<std::mutex> lock(wait_mutex_);
        auto& work = work_[kind];
        const uint64_t before = work.outstanding.fetch_add(units);
        if (before > UINT64_MAX - units) std::abort();
        if (before == 0) work.lead.store(0);
        work.allowance.store(std::max(work.allowance.load(), before + units));
        changed_.notify_all();
    }

    void Complete(Work kind, uint64_t units) noexcept {
        if (units == 0) return;
        std::lock_guard<std::mutex> lock(wait_mutex_);
        auto& work = work_[kind];
        const double pressure = pressure_.load();
        double lead = work.lead.load();
        while (!work.lead.compare_exchange_weak(
            lead, pressure > 0 ? std::max(0.0, lead - units / pressure) : 0)) {}
        const uint64_t before = work.outstanding.fetch_sub(units);
        if (before < units) std::abort();
        if (before == units) {
            work.lead.store(0);
            work.allowance.store(0);
        }
        changed_.notify_all();
    }

    uint64_t OutstandingScans() const { return scans_outstanding_.load(); }
    Stats GetStats() const {
        Stats stats;
        stats.pressure = pressure_.load();
        stats.scans_outstanding = scans_outstanding_.load();
        stats.waiters = waiters_.load();
        stats.waits = waits_.load();
        stats.wait_ns = wait_ns_.load();
        for (size_t i = 0; i < kKinds; ++i) {
            stats.compaction_outstanding[i] = work_[i].outstanding.load();
            stats.allowance[i] = work_[i].allowance.load();
            stats.scan_lead[i] = work_[i].lead.load();
        }
        return stats;
    }

private:
    struct alignas(64) Progress {
        std::atomic<uint64_t> outstanding{0};
        std::atomic<uint64_t> allowance{0};
        std::atomic<double> lead{0};
    };

    bool Fits() const {
        const double pressure = pressure_.load();
        if (pressure <= 0) return true;
        for (const auto& work : work_) {
            const uint64_t outstanding = work.outstanding.load();
            if (outstanding != 0 && work.lead.load() * pressure > work.allowance.load())
                return false;
        }
        return true;
    }

    void CompleteScan(uint64_t units) noexcept {
        if (pressure_.load() > 0) {
            for (auto& work : work_) {
                if (work.outstanding.load() == 0) continue;
                double lead = work.lead.load();
                while (!work.lead.compare_exchange_weak(lead, lead + units)) {}
            }
        }
        if (scans_outstanding_.fetch_sub(units) < units) std::abort();
        // Do not reset lead between consecutive waves/requests. Such an empty
        // scan interval is not proof that a stalled compaction made progress.
    }

    std::atomic<double> pressure_{0};
    std::array<Progress, kKinds> work_{};
    std::atomic<uint64_t> scans_outstanding_{0};
    std::atomic<uint64_t> waiters_{0}, waits_{0}, wait_ns_{0};
    // Changes that can open admission hold this through notification, as does
    // the predicate/sleep transition. Timed observation is for demand changes,
    // not compensation for lost wakeups.
    std::mutex wait_mutex_;
    std::condition_variable changed_;
};

} // namespace axiom
