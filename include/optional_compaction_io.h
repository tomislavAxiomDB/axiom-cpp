#pragma once

#include "compaction_byte_pacer.h"
#include "scan_compaction_pressure.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <mutex>
#include <stdexcept>
#include <utility>

namespace axiom {

// One merge's payload accounting. Rate/share scheduling waits before queue
// publication; ready-priority scheduling leaves admission to IoScheduler.
// Completion workers only Release and never call feedback/wait. The maximum
// workspace is the job's existing
// registered cursor/writer I/O workspace, not another allocation or device knob.
// Reducing the share never revokes issued I/O. The wide-request concurrency
// escape cannot bypass the independent byte schedule. Required range capacity
// is protected by CompactionExecutor, not by disabling this gate globally.
class OptionalCompactionIo {
public:
    enum class Scheduling { kRateAndShare, kReadyPriority };
    static constexpr uint64_t kSampleNs = 200000000;
    struct Control {
        double share;
        std::optional<double> byte_rate;
        Control(double concurrency_share = 1, std::optional<double> rate = std::nullopt)
            : share(concurrency_share), byte_rate(rate) {}
    };
    struct Stats {
        uint64_t capacity = 0, inflight = 0, peak_inflight = 0;
        uint64_t admitted_bytes = 0, waits = 0, wait_ns = 0;
        double share = 1;
        uint64_t rate_waits = 0;
        std::optional<double> byte_rate;
    };
    explicit OptionalCompactionIo(std::function<Control()> feedback,
                                  Scheduling scheduling = Scheduling::kRateAndShare,
                                  ScanCompactionPressure* scan_pressure = nullptr,
                                  size_t transfer_bytes = 0,
                                  std::function<void()> observe_pressure = {})
        : feedback_(std::move(feedback)), scheduling_(scheduling),
          scan_pressure_(scan_pressure), transfer_bytes_(transfer_bytes),
          observe_pressure_(std::move(observe_pressure)) {
        if (!feedback_) throw std::invalid_argument("optional I/O requires feedback");
        if (scan_pressure_ && scheduling_ != Scheduling::kReadyPriority)
            throw std::invalid_argument("scan pressure requires ready scheduling");
    }
    ~OptionalCompactionIo() {
        if (state_.inflight != 0 || state_.capacity != 0) std::abort();
    }
    OptionalCompactionIo(const OptionalCompactionIo&) = delete;
    OptionalCompactionIo& operator=(const OptionalCompactionIo&) = delete;

    class Permit {
    public:
        Permit() = default;
        Permit(OptionalCompactionIo* owner, uint64_t bytes,
               ScanCompactionPressure::Work kind = ScanCompactionPressure::kRead)
            : owner_(owner), bytes_(bytes), kind_(kind) {}
        Permit(const Permit&) = delete;
        Permit& operator=(const Permit&) = delete;
        Permit(Permit&& other) noexcept
            : owner_(std::exchange(other.owner_, nullptr)), bytes_(other.bytes_),
              kind_(other.kind_) {}
        Permit& operator=(Permit&& other) noexcept {
            if (this != &other) {
                Reset(); owner_ = std::exchange(other.owner_, nullptr);
                bytes_ = other.bytes_; kind_ = other.kind_;
            }
            return *this;
        }
        ~Permit() { Reset(); }
        void Reset() noexcept {
            if (auto* owner = std::exchange(owner_, nullptr)) owner->Release(bytes_, kind_);
        }
        // The queue has taken responsibility for exactly one completion.
        void Disarm() noexcept { owner_ = nullptr; }
    private:
        OptionalCompactionIo* owner_ = nullptr;
        uint64_t bytes_ = 0;
        ScanCompactionPressure::Work kind_ = ScanCompactionPressure::kRead;
    };
    class Capacity {
    public:
        Capacity(OptionalCompactionIo* owner, uint64_t bytes) : owner_(owner), bytes_(bytes) {
            if (owner_) owner_->Register(bytes_);
        }
        ~Capacity() { if (owner_) owner_->Unregister(bytes_); }
        Capacity(const Capacity&) = delete;
        Capacity& operator=(const Capacity&) = delete;
    private:
        OptionalCompactionIo* owner_;
        uint64_t bytes_;
    };

    void Register(uint64_t bytes) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (bytes > UINT64_MAX - state_.capacity)
            throw std::overflow_error("optional I/O capacity overflow");
        state_.capacity += bytes;
        changed_.notify_all();
    }
    void Unregister(uint64_t bytes) noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        if (bytes > state_.capacity) std::abort();
        state_.capacity -= bytes;
        changed_.notify_all();
    }
    Permit Acquire(uint64_t bytes,
                   ScanCompactionPressure::Work kind = ScanCompactionPressure::kRead) {
        if (bytes == 0) return {};
        if (scheduling_ == Scheduling::kReadyPriority) {
            // Caller idleness is not device capacity. With shared pressure
            // selection, withholding this request here would hide ready work
            // from that selector and could strand an otherwise idle writer.
            // The existing producer buffers and executor still bound work.
            if (scan_pressure_ && observe_pressure_) {
                const uint64_t now = Now();
                uint64_t before = last_pressure_sample_.load(std::memory_order_relaxed);
                if ((before == 0 || (now >= before && now - before >= kSampleNs)) &&
                    last_pressure_sample_.compare_exchange_strong(before, now))
                    observe_pressure_();
            }
            {
                std::lock_guard<std::mutex> lock(mutex_);
                if (bytes > UINT64_MAX - state_.inflight)
                    throw std::overflow_error("optional I/O inflight overflow");
                state_.inflight += bytes;
                state_.peak_inflight = std::max(state_.peak_inflight, state_.inflight);
                state_.admitted_bytes += bytes;
            }
            if (scan_pressure_) scan_pressure_->Begin(kind, Transfers(bytes));
            return {this, bytes, kind};
        }
        const uint64_t began = Now();
        bool waited = false, rate_waited = false;
        std::unique_lock<std::mutex> lock(mutex_);
        for (;;) {
            uint64_t now = Now();
            if (!refreshing_ && (last_sample_ == 0 || now - last_sample_ >= kSampleNs)) {
                refreshing_ = true;
                lock.unlock();
                Control control;
                try { control = feedback_(); }
                catch (...) {
                    lock.lock(); refreshing_ = false; changed_.notify_all(); throw;
                }
                lock.lock();
                now = Now();
                state_.share = std::isfinite(control.share) ? std::clamp(control.share, 0.0, 1.0) : 0.0;
                try { pacer_.SetLimit(control.byte_rate, now); }
                catch (...) { refreshing_ = false; changed_.notify_all(); throw; }
                state_.byte_rate = control.byte_rate;
                last_sample_ = now;
                refreshing_ = false;
                changed_.notify_all();
            }
            if (last_sample_ == 0) {
                changed_.wait_for(lock, std::chrono::nanoseconds(kSampleNs));
                continue;
            }
            const uint64_t rate_wait_ns = pacer_.WaitNs(now, kSampleNs);
            const uint64_t limit = state_.share >= 1 ? state_.capacity
                : static_cast<uint64_t>(static_cast<long double>(state_.capacity) * state_.share);
            if (rate_wait_ns == 0 && (state_.inflight == 0 ||
                (state_.inflight <= limit && bytes <= limit - state_.inflight))) {
                if (bytes > UINT64_MAX - state_.inflight) std::abort();
                state_.inflight += bytes;
                state_.peak_inflight = std::max(state_.peak_inflight, state_.inflight);
                state_.admitted_bytes += bytes;
                pacer_.Admit(bytes, now);
                if (waited) state_.wait_ns += Now() - began;
                return {this, bytes, kind};
            }
            if (!waited) { waited = true; ++state_.waits; }
            if (rate_wait_ns && !rate_waited) { rate_waited = true; ++state_.rate_waits; }
            // Feedback is rechecked even if no completion/producer arrives.
            // It runs outside this mutex; a one-coordinator database therefore
            // responds to demand changes without a new thread or scheduler poll.
            const auto until_sample = kSampleNs - std::min(kSampleNs - 1, now - last_sample_);
            changed_.wait_for(lock, std::chrono::nanoseconds(
                rate_wait_ns ? std::min(rate_wait_ns, until_sample) : until_sample));
        }
    }
    void Release(uint64_t bytes,
                 ScanCompactionPressure::Work kind = ScanCompactionPressure::kRead) noexcept {
        if (bytes == 0) return;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (bytes > state_.inflight) std::abort();
            state_.inflight -= bytes;
            changed_.notify_all();
        }
        // The owning read/writer path calls this only after settlement (or
        // cancellation before submission). Returning the original charge is
        // independent of short/error bytes and of subsequent storage mounts.
        if (scan_pressure_) scan_pressure_->Complete(kind, Transfers(bytes));
    }
    Stats GetStats() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return state_;
    }
private:
    uint64_t Transfers(uint64_t bytes) const {
        return transfer_bytes_ == 0 || bytes == 0 ? 1 : 1 + (bytes - 1) / transfer_bytes_;
    }
    static uint64_t Now() {
        return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
    }
    std::function<Control()> feedback_;
    const Scheduling scheduling_;
    ScanCompactionPressure* const scan_pressure_;
    const size_t transfer_bytes_;
    std::function<void()> observe_pressure_;
    std::atomic<uint64_t> last_pressure_sample_{0};
    mutable std::mutex mutex_;
    std::condition_variable changed_;
    Stats state_;
    CompactionBytePacer pacer_;
    uint64_t last_sample_ = 0;
    bool refreshing_ = false;
};
} // namespace axiom
